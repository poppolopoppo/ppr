# Compile a build-local copy of the pinned translation unit. The normal
# codec entry remains byte-for-byte unchanged and the CPM source stays pristine.
include_guard(DIRECTORY)

set(_mango_bc_dir "${mango_SOURCE_DIR}/source/external/bc")
set(_mango_bc7_source "${_mango_bc_dir}/BC6HBC7.cpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_mango_bc7_source}")
file(READ "${_mango_bc7_source}" _mango_bc7)
string(REPLACE "\r\n" "\n" _mango_bc7 "${_mango_bc7}")
string(SHA256 _mango_bc7_hash "${_mango_bc7}")
if(NOT _mango_bc7_hash STREQUAL "9f9b9004e3f6a8ce86efc77e2751ead5dc193318209a40f4a3a528fb8bfb0993")
    message(FATAL_ERROR "Mango BC6HBC7.cpp differs from the reviewed Forge source pin")
endif()

string(APPEND _mango_bc7 [=[

namespace mango::image
{
    void encode_block_bc7_forge(const TextureCompression& info, u8* output, const u8* input, size_t stride)
    {
        MANGO_UNREFERENCED(info);
        static_assert(sizeof(D3DX_BC7) == 16, "D3DX_BC7 should be 16 bytes");
        reinterpret_cast<D3DX_BC7*>(output)->Encode(DirectX::BC_FLAGS_USE_3SUBSETS, input, stride);
    }
}
]=])

set(_mango_bc7_dir "${CMAKE_CURRENT_BINARY_DIR}/ppr-mango")
set(_mango_bc7_patched "${_mango_bc7_dir}/BC6HBC7.cpp")
file(MAKE_DIRECTORY "${_mango_bc7_dir}")
file(WRITE "${_mango_bc7_patched}.in" "${_mango_bc7}")
configure_file("${_mango_bc7_patched}.in" "${_mango_bc7_patched}" COPYONLY)

get_target_property(_mango_sources mango-image SOURCES)
list(FIND _mango_sources "${_mango_bc7_source}" _mango_bc7_index)
if(_mango_bc7_index EQUAL -1)
    message(FATAL_ERROR "Mango no longer registers the reviewed BC6HBC7.cpp on mango-image")
endif()
list(REMOVE_AT _mango_sources ${_mango_bc7_index})
list(INSERT _mango_sources ${_mango_bc7_index} "${_mango_bc7_patched}")
set_property(TARGET mango-image PROPERTY SOURCES "${_mango_sources}")
set_property(SOURCE "${_mango_bc7_patched}" TARGET_DIRECTORY mango-image
    PROPERTY INCLUDE_DIRECTORIES "${_mango_bc_dir}")
