ossia_use_system(use_sys Servus)
if(use_sys)
  find_package(Servus CONFIG GLOBAL)
endif()

if(NOT TARGET Servus_iface)
  add_subdirectory(3rdparty/Servus EXCLUDE_FROM_ALL)
endif()

if(TARGET dnssd-static AND NOT OSSIA_QML_ONLY AND NOT OSSIA_UNITY3D_ONLY AND NOT OSSIA_MAX_ONLY)
  install(TARGETS dnssd-static
    EXPORT ossia-targets
    COMPONENT Devel
    ARCHIVE DESTINATION lib/static)
endif()
