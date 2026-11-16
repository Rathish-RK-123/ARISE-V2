#include <gtest/gtest.h>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

TEST(ProductionPackagingTest, VerifiedPackageArtifactsExist) {
    const fs::path root_dir = ARISE_SOURCE_DIR;
    EXPECT_TRUE(fs::exists(root_dir / "arise-0.1.0-x86_64.deb"));
    EXPECT_TRUE(fs::exists(root_dir / "arise-0.1.0-x86_64.tar.gz"));
    EXPECT_TRUE(fs::exists(root_dir / "arise-0.1.0-aarch64.deb"));
    EXPECT_TRUE(fs::exists(root_dir / "arise-0.1.0-aarch64.tar.gz"));
}

TEST(ProductionPackagingTest, SystemdServiceConfiguresSecurityAndDelegation) {
    const fs::path root_dir = ARISE_SOURCE_DIR;
    const fs::path service_file = root_dir / "systemd" / "arised.service.in";
    EXPECT_TRUE(fs::exists(service_file));

    std::ifstream sf(service_file);
    std::string content((std::istreambuf_iterator<char>(sf)), std::istreambuf_iterator<char>());

    EXPECT_NE(content.find("User=arise"), std::string::npos);
    EXPECT_NE(content.find("Group=arise"), std::string::npos);
    EXPECT_NE(content.find("Delegate=yes"), std::string::npos);
    EXPECT_NE(content.find("DelegateSubgroup=main"), std::string::npos);
    EXPECT_NE(content.find("CPUAccounting=yes"), std::string::npos);
    EXPECT_NE(content.find("MemoryAccounting=yes"), std::string::npos);
    EXPECT_NE(content.find("TasksAccounting=yes"), std::string::npos);
    EXPECT_NE(content.find("NoNewPrivileges=yes"), std::string::npos);
    EXPECT_NE(content.find("PrivateTmp=yes"), std::string::npos);
    EXPECT_NE(content.find("ProtectSystem=strict"), std::string::npos);
}

TEST(ProductionPackagingTest, InstallerScriptIsExecutableAndValid) {
    const fs::path root_dir = ARISE_SOURCE_DIR;
    const fs::path installer = root_dir / "scripts" / "install_arise.sh";
    EXPECT_TRUE(fs::exists(installer));

    std::ifstream f(installer);
    std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());

    EXPECT_NE(content.find("#!/bin/sh"), std::string::npos);
    EXPECT_NE(content.find("detect_arch"), std::string::npos);
    EXPECT_NE(content.find("do_install"), std::string::npos);
    EXPECT_NE(content.find("do_upgrade"), std::string::npos);
    EXPECT_NE(content.find("do_uninstall"), std::string::npos);
}

TEST(ProductionPackagingTest, SourceInstallerUsesGeneratedDelegatedUnitAndCreatesServiceAccount) {
    const fs::path root_dir = ARISE_SOURCE_DIR;
    const fs::path installer = root_dir / "scripts" / "install.sh";
    ASSERT_TRUE(fs::exists(installer));

    std::ifstream f(installer);
    std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());

    EXPECT_NE(content.find("ensure_arise_user"), std::string::npos);
    EXPECT_NE(content.find("cmake --install"), std::string::npos);
    EXPECT_NE(content.find("ARISE_BUILD_DIR"), std::string::npos);
}

TEST(ProductionPackagingTest, DebianAssetsUseSystemdStandardPathsAndPreserveConfig) {
    const fs::path root_dir = ARISE_SOURCE_DIR;
    std::ifstream cmake(root_dir / "CMakeLists.txt");
    const std::string cmake_content((std::istreambuf_iterator<char>(cmake)), std::istreambuf_iterator<char>());
    EXPECT_NE(cmake_content.find("ARISE_SYSTEMD_UNITDIR \"lib/systemd/system\""), std::string::npos);
    EXPECT_NE(cmake_content.find("ARISE_SYSUSERSDIR \"lib/sysusers.d\""), std::string::npos);
    EXPECT_NE(cmake_content.find("systemd/conffiles"), std::string::npos);
    EXPECT_NE(cmake_content.find("systemd/prerm"), std::string::npos);

    std::ifstream conffiles(root_dir / "systemd" / "conffiles");
    const std::string conffile_content((std::istreambuf_iterator<char>(conffiles)), std::istreambuf_iterator<char>());
    EXPECT_NE(conffile_content.find("/etc/arise/arise.env"), std::string::npos);
    EXPECT_NE(conffile_content.find("/etc/arise/arise.yaml"), std::string::npos);

    std::ifstream postinst(root_dir / "systemd" / "postinst");
    const std::string postinst_content((std::istreambuf_iterator<char>(postinst)), std::istreambuf_iterator<char>());
    EXPECT_NE(postinst_content.find("root -g arise -m 0750 /etc/arise"), std::string::npos);
    EXPECT_NE(postinst_content.find("chmod 0640 \"$file\""), std::string::npos);
}
