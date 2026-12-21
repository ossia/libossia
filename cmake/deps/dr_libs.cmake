ossia_use_system(use_sys dr_libs)
if(use_sys)
  find_path(DR_LIBS_INCLUDE_DIR dr_wav.h)
  if(DR_LIBS_INCLUDE_DIR)
    # Probe the exact candidate, even when a different dr_wav.h is on the include path.
    try_compile(OSSIA_DRWAV_HAS_METADATA
      SOURCE_FROM_CONTENT drwav_metadata.cpp "
        #include \"${DR_LIBS_INCLUDE_DIR}/dr_wav.h\"
        #include <type_traits>
        int main() {
          static_assert(DRWAV_WITH_METADATA != 0);
          static_assert(sizeof(drwav_acid) == 24);
          drwav wav{};
          drwav_metadata m{};
          m.type = drwav_metadata_type_list_label;
          m.data.labelOrNote.stringLength = 1;
          m.data.labelOrNote.pString = nullptr;
          m.data.acid.flags = drwav_acid_flag_one_shot | drwav_acid_flag_stretch;
          m.data.acid.reserved1 = 0;
          m.data.smpl.pLoops = nullptr;
          m.data.unknown.chunkLocation = drwav_metadata_location_top_level;
          wav.pMetadata = &m;
          wav.metadataCount = 1;
          static_assert(std::is_same_v<decltype(drwav_init_memory_ex(
              &wav, nullptr, 0, nullptr, nullptr, DRWAV_WITH_METADATA, nullptr)), drwav_bool32>);
          static_assert(std::is_same_v<decltype(drwav_take_ownership_of_metadata(&wav)), drwav_metadata*>);
        }"
      CXX_STANDARD 20
      NO_CACHE)
  endif()
endif()

if(NOT use_sys OR NOT DR_LIBS_INCLUDE_DIR OR NOT OSSIA_DRWAV_HAS_METADATA)
  set(DR_LIBS_INCLUDE_DIR "${OSSIA_3RDPARTY_FOLDER}/dr_libs")
endif()

add_library(dr_libs INTERFACE IMPORTED GLOBAL)
add_library(dr_libs::dr_libs ALIAS dr_libs)
target_include_directories(dr_libs INTERFACE "$<BUILD_INTERFACE:${DR_LIBS_INCLUDE_DIR}>")
