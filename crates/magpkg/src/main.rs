use anyhow::{Context, Result, bail, ensure};
use clap::{ArgGroup, Args, Parser, Subcommand};
use magpkg::{
    archive::{self, Format},
    fetch::Imports,
    install::{self, Closure},
    recipe::Recipe,
    sandbox,
    store::{Store, publish},
};
use magpkg_jsonnet::evaluation::{Source, evaluate};
use std::{
    env,
    path::{Path, PathBuf},
};
use tempfile::NamedTempFile;

#[derive(Parser)]
#[command(
    name = "magpkg",
    about = "Build and install packages from Jsonnet manifests",
    version
)]
struct Cli {
    #[arg(global = true, long, short = 's', env = "MAGPKG_STORE")]
    store: Option<PathBuf>,
    #[command(subcommand)]
    command: Commands,
}
#[derive(Args)]
#[command(group(ArgGroup::new("manifest").required(true).args(["file","expression"])))]
struct BuildArgs {
    #[arg(short, long)]
    file: Option<String>,
    #[arg(short, long)]
    expression: Option<String>,
    #[arg(short='j',long,default_value_t=std::thread::available_parallelism().map_or(1,usize::from))]
    parallelism: usize,
    #[arg(short, long)]
    verbose: bool,
}
#[derive(Subcommand)]
enum Commands {
    /// Create a local package and download store.
    Init,
    /// Remove abandoned store work files.
    Clean {
        #[arg(long)]
        dry_run: bool,
    },
    /// Build the selected packages and their dependencies.
    Build(BuildArgs),
    /// Export the selected runtime filesystem.
    Export {
        #[command(flatten)]
        args: BuildArgs,
        #[arg(short, long)]
        output: PathBuf,
        #[arg(long)]
        format: Option<String>,
    },
    /// Reconcile the selected packages into a directory.
    Install {
        #[command(flatten)]
        args: BuildArgs,
        #[arg(long)]
        root: PathBuf,
        #[arg(long)]
        dry_run: bool,
    },
    #[command(name = "__sandbox", hide = true)]
    Sandbox {
        root: PathBuf,
        interpreter: String,
        jobs: usize,
        parent: libc::pid_t,
    },
    #[command(name = "__unpack", hide = true)]
    Unpack {
        archive: PathBuf,
        #[arg(long)]
        build_root: bool,
    },
}
fn recipe(args: &BuildArgs) -> Result<Recipe> {
    ensure!(args.parallelism > 0, "invalid parallelism");
    let mut imports = Imports::default();
    let source = if let Some(expr) = &args.expression {
        Source {
            name: "<cmdline>".into(),
            bytes: expr.as_bytes().into(),
        }
    } else {
        imports.read("", args.file.as_ref().context("missing manifest")?)?
    };
    let graph = evaluate(source, &mut imports).map_err(anyhow::Error::msg)?;
    Recipe::decode(&graph)
}
fn format(output: &Path, explicit: Option<&str>) -> Result<Format> {
    let name = output.to_string_lossy();
    let inferred = if name.ends_with(".tar.gz") || name.ends_with(".tgz") {
        Some(Format::Gzip)
    } else if name.ends_with(".tar.zst") {
        Some(Format::Zstd)
    } else if name.ends_with(".tar") {
        Some(Format::Tar)
    } else {
        None
    };
    let chosen = match explicit {
        None => None,
        Some("tar") => Some(Format::Tar),
        Some("tar.gz") => Some(Format::Gzip),
        Some("tar.zst") => Some(Format::Zstd),
        Some(other) => bail!("unknown export format {other}"),
    };
    ensure!(
        chosen.is_none() || inferred.is_none() || chosen == inferred,
        "export format conflicts with filename"
    );
    chosen
        .or(inferred)
        .or_else(|| (name == "-").then_some(Format::Tar))
        .context("cannot infer export format")
}
fn run(cli: Cli) -> Result<i32> {
    match &cli.command {
        Commands::Unpack {
            archive,
            build_root,
        } => {
            archive::unpack_here(archive, *build_root)?;
            return Ok(0);
        }
        Commands::Sandbox {
            root,
            interpreter,
            jobs,
            parent,
        } => {
            return sandbox::run(root, interpreter, *jobs, *parent);
        }
        _ => {}
    }
    let path = cli
        .store
        .or_else(|| env::var_os("HOME").map(|h| PathBuf::from(h).join(".magpkg/store")))
        .context("missing store path")?;
    let store = Store::open(&path, matches!(cli.command, Commands::Init))?;
    let args = match &cli.command {
        Commands::Init => {
            println!("{}", store.root.display());
            return Ok(0);
        }
        Commands::Clean { dry_run } => {
            store.clean(*dry_run)?;
            return Ok(0);
        }
        Commands::Build(args) | Commands::Export { args, .. } | Commands::Install { args, .. } => {
            args
        }
        _ => unreachable!(),
    };
    let output_format = if let Commands::Export {
        output, format: f, ..
    } = &cli.command
    {
        Some(format(output, f.as_deref())?)
    } else {
        None
    };
    let recipe = recipe(args)?;
    ensure!(
        recipe.array || !matches!(cli.command, Commands::Install { .. }),
        "install manifests must be arrays"
    );
    store.build(
        &recipe,
        args.parallelism,
        args.verbose,
        matches!(cli.command, Commands::Build(_)),
    )?;
    if matches!(cli.command, Commands::Build(_)) {
        return Ok(0);
    }
    let closure = Closure::load(&store, &recipe)?;
    match cli.command {
        Commands::Export { output, .. } => {
            let format = output_format.unwrap();
            if output == Path::new("-") {
                archive::pack(std::io::stdout().lock(), &closure.files, format)?;
            } else {
                let parent = output
                    .parent()
                    .filter(|p| !p.as_os_str().is_empty())
                    .unwrap_or(Path::new("."));
                let mut tmp = NamedTempFile::new_in(parent)?;
                archive::pack(&mut tmp, &closure.files, format)?;
                publish(tmp, &output)?;
            }
        }
        Commands::Install { root, dry_run, .. } => install::install(&root, closure, dry_run)?,
        _ => unreachable!(),
    }
    Ok(0)
}
fn main() {
    let cli = Cli::parse();
    match run(cli) {
        Ok(code) => std::process::exit(code),
        Err(err) => {
            eprintln!("magpkg: {err:#}");
            std::process::exit(1)
        }
    }
}
