// SPDX-License-Identifier: MPL-2.0
#include <doctest.h>

#include <array>
#include <cerrno>
#include <spawn.h>
#include <string>
#include <sys/wait.h>

extern char** environ;

TEST_CASE("CAD agent package CLI contract" * doctest::test_suite("fast")) {
    std::string python = BZ_CAD_AGENT_TEST_PYTHON;
    std::string isolate = "-I";
    std::string noCache = "-B";
    std::string suite = BZ_SOURCE_DIR "/tests/skills/test_cad_agent_package.py";
    const std::array<char*, 5> args{python.data(), isolate.data(), noCache.data(), suite.data(), nullptr};

    pid_t child = 0;
    const int spawnError = posix_spawn(&child, python.c_str(), nullptr, nullptr, args.data(), environ);
    REQUIRE(spawnError == 0);

    int status = 0;
    pid_t waited = 0;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited == -1 && errno == EINTR);

    REQUIRE(waited == child);
    REQUIRE(WIFEXITED(status));
    CHECK(WEXITSTATUS(status) == 0);
}
