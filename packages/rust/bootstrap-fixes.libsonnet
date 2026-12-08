// Each feature is already implemented by the preceding compiler.
local fixes = {
  '1.94.0': {
    commands: |||
      enable debug_closure_helpers rustc_hir rustc_hir_analysis rustc_target
      enable iter_chain rustc_lint
      enable maybe_uninit_slice rustc_arena
      enable new_zeroed_alloc rustc_index
      enable round_char_boundary rustc_ast_lowering rustc_middle rustc_session rustc_span
      enable slice_as_array rustc_codegen_llvm
      enable strict_overflow_ops rustc_const_eval
      # Rust 1.90's concat macro cannot turn an integer literal into an identifier.
      # Pair each upstream four-digit number with its error-code identifier.
      sed -Ei 's/^([0-9]{4}),/E\1: \1,/' compiler/rustc_error_codes/src/lib.rs
    |||,
    patch: importstr 'bootstrap-1.94.0.patch',
  },
  '1.100.1': {
    environment: |||
      # Rust 1.94 crashes when its MIR inliner reads attributes of a synthetic coroutine body.
      # x.py applies this flag only to the preceding compiler.
      export RUSTFLAGS_BOOTSTRAP=-Zinline-mir=no
    |||,
    commands: |||
      enable assert_matches rustc_ast_lowering rustc_borrowck rustc_builtin_macros \
        rustc_codegen_llvm rustc_codegen_ssa rustc_const_eval rustc_data_structures rustc_errors \
        rustc_hir_analysis rustc_hir_typeck rustc_infer rustc_lint rustc_middle rustc_mir_build \
        rustc_mir_dataflow rustc_mir_transform rustc_next_trait_solver rustc_parse rustc_privacy \
        rustc_resolve rustc_symbol_mangling rustc_trait_selection rustc_ty_utils rustc_type_ir
      enable bool_to_result rustc_ast_lowering
      enable box_as_ptr rustc_middle
      enable box_vec_non_null rustc_arena
      enable cfg_select rustc_ast_lowering rustc_data_structures rustc_span
      enable cold_path rustc_data_structures
      enable if_let_guard rustc_ast rustc_ast_lowering rustc_ast_passes rustc_attr_parsing \
        rustc_borrowck rustc_builtin_macros rustc_codegen_llvm rustc_codegen_ssa rustc_const_eval \
        rustc_expand rustc_hir_analysis rustc_hir_typeck rustc_lint rustc_metadata rustc_middle \
        rustc_mir_build rustc_mir_transform rustc_monomorphize rustc_next_trait_solver rustc_parse \
        rustc_passes rustc_resolve rustc_span rustc_trait_selection rustc_ty_utils rustc_type_ir
      enable new_range_api rustc_abi rustc_codegen_llvm rustc_codegen_ssa rustc_const_eval \
        rustc_data_structures rustc_index rustc_middle rustc_public rustc_transmute rustc_ty_utils
      enable path_is_empty rustc_codegen_ssa
      enable push_mut rustc_arena
      enable result_option_map_or_default rustc_metadata
      enable string_from_utf8_lossy_owned rustc_codegen_ssa
      enable strip_circumfix rustc_codegen_ssa rustc_trait_selection
    |||,
    patch: importstr 'bootstrap-1.100.1.patch',
  },
};

function(version)
local fix = fixes[version];
std.get(fix, 'environment', '') + |||
  patch_bootstrap() (
    cd "$src"
    enable() {
      feature=$1
      shift
      for crate do
        sed -i "1i#![cfg_attr(bootstrap, feature($feature))]" "compiler/$crate/src/lib.rs"
      done
    }
||| + "patch --fuzz=0 -p1 <<'RUST_BOOTSTRAP_PATCH'\n" + fix.patch + 'RUST_BOOTSTRAP_PATCH\n' + fix.commands + ')\n'
