/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteString.h>
#include <LibCore/DirIterator.h>
#include <LibCore/System.h>
#include <LibTest/TemporaryDirectory.h>
#include <LibTest/TestCase.h>

// A path with a NUL byte in it names one file to the caller and, cut off at the NUL as a C string, another to the system.
// "dir/a\0b" would reach dir/a. Every wrapper refuses such a path with EINVAL, and leaves the file it would have reached
// alone.
TEST_CASE(paths_with_a_nul_byte_are_refused)
{
    Test::TemporaryDirectory directory { "TestLibCoreSystem"sv };
    auto file_path = directory.path().append("a"sv).string();
    auto subdirectory_path = directory.path().append("d"sv).string();
    {
        auto fd = TRY_OR_FAIL(Core::System::open(file_path, O_CREAT | O_WRONLY, 0600));
        TRY_OR_FAIL(Core::System::close(fd));
    }
    TRY_OR_FAIL(Core::System::mkdir(subdirectory_path, 0700));

    auto with_nul = [](ByteString const& path) {
        return ByteString::formatted("{}\0b", path);
    };
    auto file_with_nul = with_nul(file_path);
    auto subdirectory_with_nul = with_nul(subdirectory_path);
    auto other_path = directory.path().append("other"sv).string();
    EXPECT_EQ(file_with_nul.length(), file_path.length() + 2);

    auto expect_einval = [](auto result) {
        EXPECT(result.is_error());
        if (result.is_error())
            EXPECT_EQ(result.error().code(), EINVAL);
    };

    expect_einval(Core::System::open(file_with_nul, O_RDONLY));
    expect_einval(Core::System::stat(file_with_nul));
    expect_einval(Core::System::lstat(file_with_nul));
    expect_einval(Core::System::fstatat(AT_FDCWD, file_with_nul, 0));
    expect_einval(Core::System::statfs(file_with_nul));
    expect_einval(Core::System::access(file_with_nul, R_OK));
    expect_einval(Core::System::chmod(file_with_nul, 0700));
    expect_einval(Core::System::utimensat(AT_FDCWD, file_with_nul, nullptr, 0));
    expect_einval(Core::System::unlink(file_with_nul));
    expect_einval(Core::System::rename(file_with_nul, other_path));
    expect_einval(Core::System::rename(other_path, file_with_nul));
    expect_einval(Core::System::renameat(AT_FDCWD, file_with_nul, AT_FDCWD, other_path));
    expect_einval(Core::System::link(file_with_nul, other_path));
    expect_einval(Core::System::symlink(other_path, file_with_nul));
    expect_einval(Core::System::rmdir(subdirectory_with_nul));
    expect_einval(Core::System::mkdir(subdirectory_with_nul, 0700));
    expect_einval(Core::System::chdir(subdirectory_with_nul));

    Core::DirIterator iterator { subdirectory_with_nul };
    EXPECT(iterator.has_error());
    if (iterator.has_error())
        EXPECT_EQ(iterator.error().code(), EINVAL);

    // The files those paths would have reached are still there, and unchanged.
    auto file = TRY_OR_FAIL(Core::System::stat(file_path));
    EXPECT_EQ(file.st_mode & 0777, static_cast<mode_t>(0600));
    auto subdirectory = TRY_OR_FAIL(Core::System::stat(subdirectory_path));
    EXPECT(S_ISDIR(subdirectory.st_mode));
    expect_einval(Core::System::path_for_syscall(file_with_nul, "test"sv));
    EXPECT(Core::System::stat(other_path).is_error());
    EXPECT_EQ(TRY_OR_FAIL(Core::System::path_for_syscall(file_path, "test"sv)), file_path);
}
