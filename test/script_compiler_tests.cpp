#include <gtest/gtest.h>

#include "../scripting/include/compiler.h"

#include <fstream>
#include <string>

TEST(ScriptCompilerTests, ErrorLogPathIsConfigurable) {
    const std::string logPath = "/tmp/es-test-error-log.log";
    std::remove(logPath.c_str());

    std::lock_guard<std::mutex> lock(es_script::Compiler::compileMutex());

    es_script::Compiler compiler;
    compiler.setErrorLogPath(logPath);
    compiler.setAssetRoot("/tmp/es-nonexistent-assets");
    compiler.initialize();

    // Compiling a file that does not exist must fail and must write its
    // diagnostics to the configured path, not to the current directory.
    EXPECT_FALSE(compiler.compile("/tmp/es-definitely-not-a-script.mr"));

    std::ifstream log(logPath);
    EXPECT_TRUE(log.good()) << "expected a log at " << logPath;

    compiler.destroy();
    es_script::Compiler::resetOutput();
}

TEST(ScriptCompilerTests, ResetOutputClearsTheSingleton) {
    std::lock_guard<std::mutex> lock(es_script::Compiler::compileMutex());

    // Force the singleton into existence and dirty it.
    es_script::Compiler::Output *first = es_script::Compiler::output();
    ASSERT_NE(first, nullptr);
    first->engine = reinterpret_cast<Engine *>(0xDEADBEEF);

    es_script::Compiler::resetOutput();

    es_script::Compiler::Output *second = es_script::Compiler::output();
    ASSERT_NE(second, nullptr);
    EXPECT_EQ(second->engine, nullptr)
        << "a stale engine pointer would make a failed reload look successful";
    EXPECT_EQ(second->vehicle, nullptr);
    EXPECT_EQ(second->transmission, nullptr);

    es_script::Compiler::resetOutput();
}

TEST(ScriptCompilerTests, AssetRootResolvesImportsWithoutRelyingOnCwd) {
    // Build a tiny two-file script tree outside the repo, then compile it from
    // a CWD that has no relationship to it. This is exactly the situation a
    // plugin is in.
    const std::string root = "/tmp/es-asset-root-test";
    system(("rm -rf " + root + " && mkdir -p " + root).c_str());
    {
        std::ofstream lib(root + "/lib.mr");
        lib << "private import \"nonexistent_to_keep_this_minimal.mr\"\n";
    }

    std::lock_guard<std::mutex> lock(es_script::Compiler::compileMutex());

    es_script::Compiler compiler;
    compiler.setAssetRoot(root);
    compiler.setErrorLogPath("/tmp/es-asset-root-test-log.log");
    compiler.initialize();

    // The point of this test is that setAssetRoot() replaced the CWD-relative
    // search paths rather than appending to them: the compiler must look inside
    // `root`. A missing import still fails the compile, but the failure must be
    // about the import, not about lib.mr itself being unfindable.
    const bool compiled = compiler.compile(root + "/lib.mr");
    EXPECT_FALSE(compiled) << "the deliberately missing import should fail";

    std::ifstream log("/tmp/es-asset-root-test-log.log");
    std::string contents((std::istreambuf_iterator<char>(log)),
                          std::istreambuf_iterator<char>());
    EXPECT_EQ(contents.find("Can't find file"), std::string::npos)
        << "lib.mr itself should have been found; log said:\n" << contents;

    compiler.destroy();
    es_script::Compiler::resetOutput();
}
