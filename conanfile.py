import os

from conan import ConanFile
from conan.tools.build import can_run
from conan.tools.cmake import CMake, CMakeDeps, CMakeToolchain, cmake_layout
from conan.tools.files import copy

required_conan_version = ">=2.0"


class Ed2kdConan(ConanFile):
    name = "ed2kd"
    description = "eDonkey2000 server"
    package_type = "application"
    settings = "os", "arch", "compiler", "build_type"
    exports_sources = "CMakeLists.txt", "LICENSE", "src/*", "eb/*", "tests/*"

    def set_version(self):
        # can be overridden by --version
        self.version = self.version or "17.15"

    def configure(self):
        # plain C project
        self.settings.rm_safe("compiler.cppstd")
        self.settings.rm_safe("compiler.libcxx")

    def requirements(self):
        self.requires("inih/63")
        self.requires("libevent/2.1.12")
        self.requires("parg/1.0.3")
        self.requires("sqlite3/3.55.0")
        self.requires("uthash/2.3.0")
        self.requires("zlib/1.4")

    def build_requirements(self):
        if not self.conf.get("tools.build:skip_test", default=False, check_type=bool):
            self.test_requires("gtest/1.17.0")

    def layout(self):
        cmake_layout(self)

    def generate(self):
        CMakeDeps(self).generate()
        tc = CMakeToolchain(self)
        tc.cache_variables["ED2KD_VERSION"] = str(self.version)
        # compile_commands.json for clang-tidy and editors
        tc.cache_variables["CMAKE_EXPORT_COMPILE_COMMANDS"] = True
        tc.generate()

    def build(self):
        cmake = CMake(self)
        cmake.configure()
        cmake.build()
        # does nothing when tools.build:skip_test is set
        if can_run(self):
            cmake.ctest(cli_args=["--output-on-failure"])

    def package(self):
        copy(self, "LICENSE", self.source_folder, os.path.join(self.package_folder, "licenses"))
        CMake(self).install()
