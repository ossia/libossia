project(ossia-java Java)

find_package(Java REQUIRED)
include(UseJava)

# download JNA jar
if(NOT EXISTS ${CMAKE_CURRENT_BINARY_DIR}/jna.jar)
  file(DOWNLOAD
    https://repo1.maven.org/maven2/net/java/dev/jna/jna/5.17.0/jna-5.17.0.jar
  ${CMAKE_CURRENT_BINARY_DIR}/jna.jar
  SHOW_PROGRESS
  )
endif()

set(CMAKE_JAVA_INCLUDE_PATH "${CMAKE_CURRENT_BINARY_DIR}/jna.jar;${CMAKE_CURRENT_SOURCE_DIR}")

# Processing 4 runs sketches on Java 17, whatever the JDK that builds this is
set(CMAKE_JAVA_COMPILE_FLAGS --release 17)

# compile ossia.java
set(CMAKE_JAR_CLASSES_PREFIX "io/ossia")
add_jar(ossia-java
  io/ossia/Device.java
  io/ossia/Node.java
  io/ossia/OscQueryServer.java
  io/ossia/OscQueryMirror.java
  io/ossia/Parameter.java
  io/ossia/ParameterBuilder.java
  io/ossia/Protocol.java
  io/ossia/Value.java
  io/ossia/Domain.java
  io/ossia/MessageQueue.java

  io/ossia/Ossia.java
  io/ossia/Vec2F.java
  io/ossia/Vec3F.java
  io/ossia/Vec4F.java
  io/ossia/Type.java
  io/ossia/AccessMode.java
  io/ossia/BoundingMode.java
  io/ossia/SizeT.java
  io/ossia/SizeTByReference.java

)


set(CMAKE_JAR_CLASSES_PREFIX "")
set(CMAKE_JAVA_INCLUDE_PATH "${CMAKE_CURRENT_BINARY_DIR}/jna.jar;${CMAKE_CURRENT_SOURCE_DIR}")
add_jar(ossia-java-example example.java ENTRY_POINT example)
add_jar(ossia-java-test test.java ENTRY_POINT test)


# Copy the ossia shared object into the .jar, in the folders where JNA looks for it.
# On macOS that is one folder per architecture (darwin-aarch64, darwin-x86-64) since
# JNA 5.8, "darwin" before; the library built here is universal: each gets a copy.
set(JAVA_NAME "$<TARGET_FILE_NAME:ossia>")
if(APPLE)
  set(JAVA_FOLDERS darwin-aarch64 darwin-x86-64)
  set(JAVA_NAME libossia.dylib)
elseif(WIN32)
  # Ossia.java loads "ossia", and the library is built as ossia_x64.dll
  set(JAVA_NAME ossia.dll)
  if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(JAVA_FOLDERS win32-x86-64)
  else()
    set(JAVA_FOLDERS win32-x86)
  endif()
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
  set(JAVA_FOLDERS linux-aarch64)
elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
  set(JAVA_FOLDERS linux-x86-64)
else()
  set(JAVA_FOLDERS linux-x86)
endif()

foreach(JAVA_FOLDER ${JAVA_FOLDERS})
  add_custom_command(TARGET ossia-java POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:ossia>/${JAVA_FOLDER}"
    COMMAND "${CMAKE_COMMAND}" -E copy $<TARGET_FILE:ossia> "$<TARGET_FILE_DIR:ossia>/${JAVA_FOLDER}/${JAVA_NAME}"
    COMMAND "${Java_JAR_EXECUTABLE}" -uf ossia-java.jar -C $<TARGET_FILE_DIR:ossia> "${JAVA_FOLDER}/${JAVA_NAME}"
  )
endforeach()

install(
  FILES
    "${CMAKE_CURRENT_BINARY_DIR}/jna.jar"
    "${CMAKE_CURRENT_BINARY_DIR}/ossia-java-example.jar"
    "${CMAKE_CURRENT_BINARY_DIR}/ossia-java-test.jar"
    "${CMAKE_CURRENT_BINARY_DIR}/ossia-java.jar"
  DESTINATION
    .
)
