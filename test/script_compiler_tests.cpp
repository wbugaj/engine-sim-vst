#include <gtest/gtest.h>

#include "../scripting/include/compiler.h"

#include <cstdio>
#include <cstdlib>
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

    std::remove(logPath.c_str());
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
    // Build a script tree where the imported file is reachable ONLY through
    // the search path that setAssetRoot() adds (root + "es/"), and never
    // through the importing script's own directory. This matters because
    // piranha's analyze() first tries a path relative to the importing
    // file's own directory before it ever consults search paths -- a helper
    // placed next to the importer would resolve regardless of setAssetRoot()
    // and would prove nothing about the feature under test. Layout:
    //
    //   root/sub/lib.mr   <- compiled by absolute path; does `import "helper.mr"`
    //   root/es/helper.mr <- reachable only via the searchPath(root + "es/")
    //                        that setAssetRoot() adds
    const std::string root = "/tmp/es-asset-root-test";
    const std::string scriptPath = root + "/sub/lib.mr";
    const std::string withRootLog = "/tmp/es-asset-root-test-with-root.log";
    const std::string withoutRootLog = "/tmp/es-asset-root-test-without-root.log";

    // A failed setup would otherwise surface as a confusing failure deep in
    // the assertions below (or, worse, a false pass), so check it directly.
    ASSERT_EQ(0, std::system(("rm -rf " + root).c_str()));
    ASSERT_EQ(0, std::system(("mkdir -p " + root + "/sub " + root + "/es").c_str()));
    {
        std::ofstream lib(scriptPath);
        ASSERT_TRUE(lib.good());
        lib << "private import \"helper.mr\"\n";
    }
    {
        std::ofstream helper(root + "/es/helper.mr");
        ASSERT_TRUE(helper.good());
    }

    std::string withRootLogContents;
    std::string withoutRootLogContents;

    {
        std::lock_guard<std::mutex> lock(es_script::Compiler::compileMutex());

        // Run 1: asset root set. The import must resolve via root + "es/".
        es_script::Compiler withRoot;
        withRoot.setAssetRoot(root);
        withRoot.setErrorLogPath(withRootLog);
        withRoot.initialize();
        withRoot.compile(scriptPath);
        withRoot.destroy();
        es_script::Compiler::resetOutput();

        // Run 2: default (empty) asset root, i.e. the legacy CWD-relative
        // search paths. Those do not contain this test's helper.mr, so the
        // import must fail to resolve. This is the differential: identical
        // script, identical CWD, the only difference is setAssetRoot().
        es_script::Compiler withoutRoot;
        withoutRoot.setErrorLogPath(withoutRootLog);
        withoutRoot.initialize();
        withoutRoot.compile(scriptPath);
        withoutRoot.destroy();
        es_script::Compiler::resetOutput();
    }

    {
        std::ifstream f(withRootLog);
        withRootLogContents.assign(std::istreambuf_iterator<char>(f),
                                    std::istreambuf_iterator<char>());
    }
    {
        std::ifstream f(withoutRootLog);
        withoutRootLogContents.assign(std::istreambuf_iterator<char>(f),
                                       std::istreambuf_iterator<char>());
    }

    // Both runs compile lib.mr by absolute path, so the top-level file is
    // always found; neither log should report it missing.
    EXPECT_EQ(withRootLogContents.find("Can't find file"), std::string::npos)
        << "lib.mr itself should have been found (with root); log said:\n"
        << withRootLogContents;
    EXPECT_EQ(withoutRootLogContents.find("Can't find file"), std::string::npos)
        << "lib.mr itself should have been found (without root); log said:\n"
        << withoutRootLogContents;

    // The actual behaviour under test: only the run without an asset root
    // fails to resolve the import. Observed piranha diagnostic text for an
    // unresolved import is "Could not open file" (see
    // dependencies/submodules/piranha/src/compilation_error.cpp,
    // ErrorCode::FileOpenFailed).
    EXPECT_NE(withoutRootLogContents.find("Could not open file"), std::string::npos)
        << "expected the legacy-search-path run to fail resolving the import; log:\n"
        << withoutRootLogContents;
    EXPECT_EQ(withRootLogContents.find("Could not open file"), std::string::npos)
        << "setAssetRoot() should have made the import resolvable; log:\n"
        << withRootLogContents;

    std::remove(withRootLog.c_str());
    std::remove(withoutRootLog.c_str());
    std::system(("rm -rf " + root).c_str());
}
