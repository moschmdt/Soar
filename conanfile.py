# This file defines the cmake toolchain with the required dependencies to build
# Soar. The Python version is used instead of the pure text version since the
# user presets file must be changed.
#
# Conan documentation: https://docs.conan.io/2/

from conan import ConanFile
from conan.tools.cmake import CMakeToolchain, CMake, cmake_layout, CMakeDeps


class soarRecipe(ConanFile):
    name = "soar"
    version = "9.6.5"
    package_type = "application"

    # Binary configuration
    settings = "os", "compiler", "build_type", "arch"

    # with_onnxruntime: ONNX Runtime for embedding-based question linking
    # (explain question). It is built from source with its dependencies, so it
    # is off by default. Turn it on with -o "&:with_onnxruntime=True".
    options = {"with_onnxruntime": [True, False]}
    default_options = {
        "with_onnxruntime": False,
        # ONNX Runtime needs only Boost's header-only libraries (mp11)
        "boost/*:header_only": True,
        # date would otherwise download the tz database through libcurl
        "date/*:tz_db": "system",
    }

    def layout(self):
        cmake_layout(self)

    def requirements(self):
        self.requires("sqlite3/3.40.0")
        self.requires("spdlog/1.17.0")
        self.requires("gtest/1.17.0")
        # force: onnxruntime asks for nlohmann_json <3.12
        self.requires("nlohmann_json/3.12.0", force=True)
        if self.options.with_onnxruntime:
            self.requires("onnxruntime/1.24.4")

    def generate(self):
        deps = CMakeDeps(self)
        deps.generate()
        tc = CMakeToolchain(self)
        # The cmake user presets file must be changed from the default,
        # otherwise cyclic imports with toolchain file CMakePresets.json will
        # occur
        tc.user_presets_path = "ConanPresets.json"
        # The Soar presets inherit the Conan presets, so this switches the
        # CMake option on whenever the dependency is installed
        if self.options.with_onnxruntime:
            tc.cache_variables["ONNXRUNTIME"] = "ON"
        tc.generate()

    def build(self):
        cmake = CMake(self)
        cmake.configure()
        cmake.build()

    def package(self):
        cmake = CMake(self)
        cmake.install()
