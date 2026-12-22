# Applies the local dynarmic patches to the submodule checkout, in order. The patches build on each
# other, so whether they are applied is tracked for the series as a whole, by a stamp file holding its
# hash, instead of by probing each patch.
set(_nb_cpp "${CMAKE_CURRENT_LIST_DIR}/..")
set(_nb_dynarmic "${_nb_cpp}/third_party/dynarmic")
set(_nb_stamp "${_nb_dynarmic}/.ninbridge-patches")
set(_nb_patches
    small-ir-pool            # 16 KB instead of 256 KB of IR arena per compiled block
    optional-range-tracking  # UserConfig::track_code_ranges
    skip-verification        # no debug-only IR verification
    constant-branches        # fold loads from read-only memory; link branches whose target is constant
    compact-metadata         # flat arrays for block/link/fastmem records; cheaper register allocator scans
    precompile-api           # Jit::Precompile and Jit::CompiledPCs
    fast-dispatch            # arm64: inline lookup for indirect branches, no halt polling on direct links
    inline-exclusives)       # arm64: UserConfig::fastmem_exclusive_access

set(_nb_series "")
foreach(_p ${_nb_patches})
    set(_f "${_nb_cpp}/patches/dynarmic-${_p}.patch")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_f}")
    file(SHA256 "${_f}" _h)
    string(APPEND _nb_series "${_p} ${_h}\n")
endforeach()

set(_nb_applied "")
if(EXISTS "${_nb_stamp}")
    file(READ "${_nb_stamp}" _nb_applied)
endif()
if(NOT _nb_applied STREQUAL _nb_series)
    foreach(_p ${_nb_patches})
        execute_process(COMMAND git apply "${_nb_cpp}/patches/dynarmic-${_p}.patch"
            WORKING_DIRECTORY "${_nb_dynarmic}"
            RESULT_VARIABLE _r)
        if(NOT _r EQUAL 0)
            message(FATAL_ERROR "dynarmic-${_p}.patch does not apply. If the checkout has an older version of "
                "the patches (or local changes), reset it and configure again:\n"
                "  git -C ${_nb_dynarmic} checkout . && git -C ${_nb_dynarmic} clean -f .ninbridge-patches")
        endif()
    endforeach()
    file(WRITE "${_nb_stamp}" "${_nb_series}")
endif()
