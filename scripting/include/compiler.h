#ifndef ATG_ENGINE_SIM_COMPILER_H
#define ATG_ENGINE_SIM_COMPILER_H

#include "language_rules.h"

#include "engine_sim.h"
#include "piranha.h"

#include <mutex>
#include <string>
#include <vector>

namespace es_script {

    class Compiler {
    public:
        struct Output {
            Engine *engine = nullptr;
            Vehicle *vehicle = nullptr;
            Transmission *transmission = nullptr;
            Simulator::Parameters simulatorParameters;
            ApplicationSettings applicationSettings;

            std::vector<Function *> functions;
        };

    private:
        static Output *s_output;

    public:
        Compiler();
        ~Compiler();

        static Output *output();

        void initialize();
        bool compile(const piranha::IrPath &path);
        Output execute();
        void destroy();

        // Directory that search paths for `import` are resolved against. A
        // plugin's CWD is the host's, so the default CWD-relative paths cannot
        // work there. Call before initialize(); an empty value keeps the
        // legacy CWD-relative behaviour the CLI and the desktop app rely on.
        void setAssetRoot(const std::string &absolutePath) { m_assetRoot = absolutePath; }

        // Where compile() writes diagnostics. Defaults to "error_log.log" in
        // the CWD, which is fine for the CLI and unacceptable for a plugin.
        void setErrorLogPath(const std::string &path) { m_errorLogPath = path; }

        // Output is a process-wide singleton that destroy() does NOT clear.
        // Reset it between compiles, or a failed compile hands back the
        // previous run's engine pointer as though it had succeeded.
        static void resetOutput();

        // Compilation touches that singleton and piranha's global allocator, so
        // it is not reentrant. Every caller must hold this across the whole
        // initialize()/compile()/execute()/destroy() sequence.
        static std::mutex &compileMutex();

    private:
        void printError(const piranha::CompilationError *err, std::ofstream &file) const;

    private:
        LanguageRules m_rules;
        piranha::Compiler *m_compiler;
        piranha::NodeProgram m_program;

        std::string m_assetRoot;
        std::string m_errorLogPath = "error_log.log";
    };

} /* namespace es_script */

#endif /* ATG_ENGINE_SIM_COMPILER_H */