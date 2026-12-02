# ONNX Runtime for the embedding linker of explain question (CMake option
# ONNXRUNTIME). Defines the imported target onnxruntime::onnxruntime and the
# variable ONNXRUNTIME_VERSION.
#
# It uses Microsoft's prebuilt shared library from the NuGet package
# Microsoft.ML.OnnxRuntime, pinned by version and SHA-256, instead of building
# ONNX Runtime from source: since 2026-11-17 the GitHub repository
# microsoft/onnxruntime returns 404, so its source archive (and with it the
# ConanCenter recipe) cannot be downloaded. NuGet still serves the packages.
# The hash is of the package NuGet published on 2026-03-21; it matches the
# SHA-512 in NuGet's catalog.
#
# ONNXRUNTIME_URL lists where to get the package, tried in order. A mirror or a
# local file works too, e.g.
#   -DONNXRUNTIME_URL=/path/to/microsoft.ml.onnxruntime.1.24.4.nupkg
# The package is unpacked into the build directory, and the library is
# installed next to Soar's libraries (the executables find it through their
# RPATH). Linux on x86_64 and aarch64 only, for now.

set(ONNXRUNTIME_VERSION 1.24.4)
set(_ort_sha256 4b978d5065b85e7004b6c6f60ca494bd978fbe6836cbf0a0b52d82b61ab99638)
set(ONNXRUNTIME_URL
  "https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/${ONNXRUNTIME_VERSION}/microsoft.ml.onnxruntime.${ONNXRUNTIME_VERSION}.nupkg"
  CACHE STRING "URLs or files of the NuGet package Microsoft.ML.OnnxRuntime ${ONNXRUNTIME_VERSION}, tried in order")

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
  set(_ort_runtime linux-x64)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
  set(_ort_runtime linux-arm64)
else()
  message(FATAL_ERROR "Soar: ONNXRUNTIME supports Linux on x86_64 and aarch64 only, not "
    "${CMAKE_SYSTEM_NAME} on ${CMAKE_SYSTEM_PROCESSOR}. Configure with -DONNXRUNTIME=OFF.")
endif()

set(_ort_dir "${CMAKE_BINARY_DIR}/onnxruntime-${ONNXRUNTIME_VERSION}")
set(_ort_lib "${_ort_dir}/lib/libonnxruntime.so.1")
set(_ort_stamp "${_ort_dir}/unpacked")
set(_ort_done "")
if(EXISTS "${_ort_stamp}")
  file(READ "${_ort_stamp}" _ort_done)
endif()

if(NOT _ort_done STREQUAL "${_ort_sha256} ${_ort_runtime}")
  file(REMOVE_RECURSE "${_ort_dir}")
  set(_ort_download "${_ort_dir}/download.nupkg")
  set(_ort_package "")
  foreach(_url IN LISTS ONNXRUNTIME_URL)
    if(EXISTS "${_url}")
      set(_ort_package "${_url}")
      break()
    endif()
    message(STATUS "Soar: Downloading ONNX Runtime ${ONNXRUNTIME_VERSION} (125 MB) from ${_url}")
    file(DOWNLOAD "${_url}" "${_ort_download}" STATUS _status TLS_VERIFY ON)
    list(GET _status 0 _code)
    if(_code EQUAL 0)
      set(_ort_package "${_ort_download}")
      break()
    endif()
    list(GET _status 1 _message)
    message(STATUS "Soar: Download failed: ${_message}")
  endforeach()
  if(NOT _ort_package)
    message(FATAL_ERROR "Soar: Cannot get ONNX Runtime from ONNXRUNTIME_URL (${ONNXRUNTIME_URL}).")
  endif()

  file(SHA256 "${_ort_package}" _hash)
  if(NOT _hash STREQUAL _ort_sha256)
    file(REMOVE "${_ort_download}")
    message(FATAL_ERROR "Soar: ${_ort_package} has the SHA-256 ${_hash}, but "
      "Microsoft.ML.OnnxRuntime ${ONNXRUNTIME_VERSION} has ${_ort_sha256}.")
  endif()

  file(ARCHIVE_EXTRACT INPUT "${_ort_package}" DESTINATION "${_ort_dir}/package"
    PATTERNS "build/native/include/*" "runtimes/${_ort_runtime}/native/libonnxruntime.so"
             "LICENSE" "ThirdPartyNotices.txt")
  # The library's SONAME is libonnxruntime.so.1, so that is the file the
  # executables look for
  file(MAKE_DIRECTORY "${_ort_dir}/lib")
  file(COPY_FILE "${_ort_dir}/package/runtimes/${_ort_runtime}/native/libonnxruntime.so" "${_ort_lib}")
  file(REMOVE "${_ort_download}")
  file(WRITE "${_ort_stamp}" "${_ort_sha256} ${_ort_runtime}")
endif()

add_library(onnxruntime::onnxruntime SHARED IMPORTED)
set_target_properties(onnxruntime::onnxruntime PROPERTIES
  IMPORTED_LOCATION "${_ort_lib}"
  IMPORTED_SONAME "libonnxruntime.so.1"
  INTERFACE_INCLUDE_DIRECTORIES "${_ort_dir}/package/build/native/include")

install(FILES "${_ort_lib}" DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(FILES "${_ort_dir}/package/LICENSE" "${_ort_dir}/package/ThirdPartyNotices.txt"
  DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/soar/onnxruntime)
list(APPEND CMAKE_INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
