// Release pins from bootstrap3/nix-bootstrap/rust-sources.nix.
local rust(version, sha256) = {
  url: 'https://static.rust-lang.org/dist/rustc-' + version + '-src.tar.xz',
  sha256: sha256,
};
{
  'Python-3.12.12': {
    url: 'https://www.python.org/ftp/python/3.12.12/Python-3.12.12.tar.xz',
    sha256: 'fb85a13414b028c49ba18bbd523c2d055a30b56b18b92ce454ea2c51edc656c4',
  },
  'bash-5.3': {
    url: 'https://ftpmirror.gnu.org/bash/bash-5.3.tar.gz',
    sha256: '0d5cd86965f869a26cf64f4b71be7b96f90a3ba8b3d74e27e8e9d9d5550f31ba',
  },
  'certifi-2026.2.25': {
    url: 'https://files.pythonhosted.org/packages/af/2d/7bf41579a8986e348fa033a31cdd0e4121114f6bce2457e8876010b092dd/certifi-2026.2.25.tar.gz',
    sha256: 'e887ab5cee78ea814d3472169153c2d12cd43b14bd03329a39a9c6e2e80bfba7',
  },
  'cmake-3.31.8': {
    url: 'https://github.com/Kitware/CMake/releases/download/v3.31.8/cmake-3.31.8.tar.gz',
    sha256: 'e3cde3ca83dc2d3212105326b8f1b565116be808394384007e7ef1c253af6caa',
  },
  'coreutils-9.7': {
    url: 'https://ftpmirror.gnu.org/coreutils/coreutils-9.7.tar.xz',
    sha256: 'e8bb26ad0293f9b5a1fc43fb42ba970e312c66ce92c1b0b16713d7500db251bf',
  },
  'curl-8.20.0': {
    url: 'https://curl.se/download/curl-8.20.0.tar.xz',
    sha256: '63fe2dc148ba0ceae89922ef838f7e5c946272c2e78b7c59fab4b79d3ce2b896',
  },
  'findutils-4.10.0': {
    url: 'https://ftpmirror.gnu.org/findutils/findutils-4.10.0.tar.xz',
    sha256: '1387e0b67ff247d2abde998f90dfbf70c1491391a59ddfecb8ae698789f0a4f5',
  },
  'grep-3.12': {
    url: 'https://ftpmirror.gnu.org/grep/grep-3.12.tar.xz',
    sha256: '2649b27c0e90e632eadcd757be06c6e9a4f48d941de51e7c0f83ff76408a07b9',
  },
  'gzip-1.14': {
    url: 'https://mirrors.kernel.org/gnu/gzip/gzip-1.14.tar.xz',
    sha256: '01a7b881bd220bfdf615f97b8718f80bdfd3f6add385b993dcf6efd14e8c0ac6',
  },
  'libressl-4.0.0': {
    url: 'https://cdn.openbsd.org/pub/OpenBSD/LibreSSL/libressl-4.0.0.tar.gz',
    sha256: '4d841955f0acc3dfc71d0e3dd35f283af461222350e26843fea9731c0246a1e4',
  },
  'linux-6.12.10': {
    url: 'https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.12.10.tar.xz',
    sha256: '4a516e5ed748537a73cb42ec47fbbeb6df8b1298e8892c29c0e91de79095b297',
  },
  'mrustc-0.12.0': {
    url: 'https://codeload.github.com/thepowersgang/mrustc/tar.gz/2d14b09a7e75166bec4413f48f61e3b3cd4de8ca',
    sha256: '88801c05b82ffbfebb77fc431db0675237238e1e4d0161c520f1efa2f6305c75',
    filename: 'mrustc-0.12.0.tar.gz',
  },
  'patch-2.8': {
    url: 'https://ftpmirror.gnu.org/patch/patch-2.8.tar.xz',
    sha256: 'f87cee69eec2b4fcbf60a396b030ad6aa3415f192aa5f7ee84cad5e11f7f5ae3',
  },
  'pkgconf-2.5.1': {
    url: 'https://distfiles.ariadne.space/pkgconf/pkgconf-2.5.1.tar.xz',
    sha256: 'cd05c9589b9f86ecf044c10a2269822bc9eb001eced2582cfffd658b0a50c243',
  },
  'tar-1.35': {
    url: 'https://ftpmirror.gnu.org/tar/tar-1.35.tar.xz',
    sha256: '4d62ff37342ec7aed748535323930c7cf94acf71c3591882b26a7ea50f3edc16',
  },
  'xz-5.8.1': {
    url: 'https://github.com/tukaani-project/xz/releases/download/v5.8.1/xz-5.8.1.tar.xz',
    sha256: '0b54f79df85912504de0b14aec7971e3f964491af1812d83447005807513cd9e',
  },
  'zlib-1.3.1': {
    url: 'https://zlib.net/fossils/zlib-1.3.1.tar.gz',
    sha256: '9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23',
  },
  'rustc-1.100.1-src': rust('1.100.1', '0478d9d8c0e462dfc51bc277c77dab80de8f93d83a39ad8f258bf92e6678a5ad'),
  'rustc-1.90.0-src': rust('1.90.0', '6bfeaddd90ffda2f063492b092bfed925c4b8c701579baf4b1316e021470daac'),
  'rustc-1.91.0-src': rust('1.91.0', '9b94161dba3aa32192e0e75f7891912d98095ffb86087b07a05af35a0265a938'),
  'rustc-1.92.0-src': rust('1.92.0', 'ebee170bfe4c4dfc59521a101de651e5534f4dae889756a5c97ca9ea40d0c307'),
  'rustc-1.93.0-src': rust('1.93.0', 'e30d898272c587a22f77679f03c5e8192b5645c7c9ccc3407ad1106761507cea'),
  'rustc-1.94.0-src': rust('1.94.0', '0b53ae34f5c0c3612cfe1de139f9167a018cd5737bc2205664fd69ba9b25f600'),
  'rustc-1.95.0-src': rust('1.95.0', '62b67230754da642a264ca0cb9fc08820c54e2ed7b3baba0289876d4cdb48c08'),
  'rustc-1.96.0-src': rust('1.96.0', 'b99ce16cdf0ecfc761b585ac84d131b46733465a02f8ecd0ff2de9713c62ee09'),
  'rustc-1.97.1-src': rust('1.97.1', '0ed06fdaffd4722a7702e0b4eebfafc897ab8f513e8e1b247cdd7e5c6df6ded2'),
  'rustc-1.98.0-src': rust('1.98.0', '271fa73d8174f53d713c46a8310da7bf7cfdcfb8b7cfd1c2b74b84a83ae9fb1e'),
  'rustc-1.99.0-src': rust('1.99.0', 'cc41916a8c84f5d9ec4f55561b44e39f43b647b133f8a6f51be9ea13c83f7036'),
}
