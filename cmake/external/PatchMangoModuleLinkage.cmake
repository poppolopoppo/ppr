# Apply PPR's module-linkage fix to the pinned upstream Mango checkout.
#
# Script mode (-P). Mango declares header-only API at namespace scope with
# literal `static`, which gives those entities internal linkage; C++ module
# interface units cannot expose such entities, so `engine.math` cannot re-export
# the affected functions/constants. Upstream has no configuration switch for
# this. The patch only changes linkage specifiers (`static` removed, `inline`
# added where required) and does not alter any body, value, or algorithm.
#
# The checkout is patched in place because Mango's own targets and PPR's
# importers must see the same headers. Callers use a CPM cache key containing
# both the upstream pin and this recipe's hash, so a recipe change never reuses
# a checkout patched by an older recipe.
#
# Required arguments:
#   MANGO_SOURCE_DIR  checkout to patch
#   MANGO_PATCH       .patch file to apply (CMAKE_CURRENT_LIST_DIR/MangoModuleLinkage.patch)
#
# Fails closed: a checkout that is neither pristine nor already patched aborts
# the configure instead of guessing.

if(NOT DEFINED MANGO_SOURCE_DIR OR NOT MANGO_SOURCE_DIR)
    message(FATAL_ERROR "PatchMangoModuleLinkage: MANGO_SOURCE_DIR is required")
endif()
if(NOT DEFINED MANGO_PATCH OR NOT MANGO_PATCH)
    message(FATAL_ERROR "PatchMangoModuleLinkage: MANGO_PATCH is required")
endif()
if(NOT IS_DIRECTORY "${MANGO_SOURCE_DIR}")
    message(FATAL_ERROR "PatchMangoModuleLinkage: '${MANGO_SOURCE_DIR}' is not a directory")
endif()
if(NOT EXISTS "${MANGO_PATCH}")
    message(FATAL_ERROR "PatchMangoModuleLinkage: patch '${MANGO_PATCH}' does not exist")
endif()

find_package(Git QUIET)
if(NOT GIT_EXECUTABLE)
    message(FATAL_ERROR "PatchMangoModuleLinkage: git is required to patch the Mango checkout")
endif()

execute_process(
    COMMAND "${GIT_EXECUTABLE}" -C "${MANGO_SOURCE_DIR}" apply --check "${MANGO_PATCH}"
    RESULT_VARIABLE _mango_patch_pristine
    OUTPUT_QUIET
    ERROR_QUIET
)

if(_mango_patch_pristine EQUAL 0)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${MANGO_SOURCE_DIR}" apply --whitespace=nowarn "${MANGO_PATCH}"
        RESULT_VARIABLE _mango_patch_apply
        OUTPUT_VARIABLE _mango_patch_apply_output
        ERROR_VARIABLE _mango_patch_apply_output
    )
    if(NOT _mango_patch_apply EQUAL 0)
        message(FATAL_ERROR "PatchMangoModuleLinkage: patch application failed: ${_mango_patch_apply_output}")
    endif()
    message(STATUS "Mango module-linkage patch applied")
else()
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${MANGO_SOURCE_DIR}" apply --reverse --check "${MANGO_PATCH}"
        RESULT_VARIABLE _mango_patch_already_applied
        OUTPUT_QUIET
        ERROR_QUIET
    )
    if(NOT _mango_patch_already_applied EQUAL 0)
        message(FATAL_ERROR
            "PatchMangoModuleLinkage: '${MANGO_SOURCE_DIR}' is neither the reviewed upstream pin nor "
            "the reviewed patched state; clear that CPM source-cache entry and reconfigure")
    endif()
    message(STATUS "Mango module-linkage patch already applied")
endif()
