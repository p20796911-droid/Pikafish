#ifndef NNUE_STUB_H_INCLUDED
#define NNUE_STUB_H_INCLUDED

// Replacement for JuyanFish's NNUE network: evaluation is provided by the
// XHNNUE01-format network (xh_nnue.h), with the accumulator maintained
// inside Position::StateInfo. These types keep the search/engine plumbing
// unchanged.

#include <cstdio>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

#include "position.h"
#include "types.h"
#include "xh_nnue.h"

namespace Stockfish::Eval::NNUE {

struct EvalFile {
    std::optional<std::filesystem::path> current;
    std::string                          defaultName;
};

class AccumulatorStack {
   public:
    void     reset() {}
    Dirties& push(const Position&) {
        return dirties;
    }
    void pop() {}

   private:
    Dirties dirties;
};

struct AccumulatorCaches {
    explicit AccumulatorCaches(const class Network&) {}
    void clear(const class Network&) {}
};

class Network {
   public:
    void load(const std::filesystem::path& binaryDirectory,
              const std::filesystem::path& file,
              EvalFile&                    evalFile) {
        std::string err;
        auto        tryLoad = [&](const std::filesystem::path& p) {
            return !p.empty() && std::filesystem::is_regular_file(p) && XH::load(p.string(), err);
        };
        // Default/empty EvalFile -> network embedded in the binary (release
        // builds only), so a GUI that never sets EvalFile still gets a
        // loaded network.
        const bool wantEmbedded = file.empty() || file.filename() == "embedded.nnue";
        bool       ok           = false;
        std::string warn;
        if (wantEmbedded) {
            ok = XH::loadEmbedded(err);
            if (ok)
                std::snprintf(sourceDesc, sizeof(sourceDesc), "%s",
                              "embedded network (zstd-compressed in exe, no EvalFile needed)");
        }
        else {
            ok = tryLoad(file) || tryLoad(binaryDirectory / file);
            if (ok)
                std::snprintf(sourceDesc, sizeof(sourceDesc), "external file %s",
                              file.string().c_str());
            else if (!XH::loaded()) {
                // Explicit EvalFile failed and nothing loaded yet: fall back
                // to the embedded network instead of silently playing weak.
                warn = "WARNING EvalFile '" + file.string() + "' failed to load ("
                     + (err.empty() ? std::string("file not found") : err)
                     + "); falling back to embedded network";
                ok = XH::loadEmbedded(err);
                if (ok)
                    std::snprintf(sourceDesc, sizeof(sourceDesc), "%s", warn.c_str());
            }
        }
        if (ok) {
            evalFile.current = file;
            loadError[0] = 0;
        }
        else
            std::snprintf(loadError, sizeof(loadError), "%s",
                          err.empty() ? "file not found" : err.c_str());
    }

    void verify(std::function<void(std::string_view)> onVerify,
                const EvalFile&                       evalFile,
                const std::filesystem::path&          file) const {
        if (XH::loaded() && !loadError[0])
            onVerify(std::string(XH::threatEnabled() ? "XHNNUE04" : XH::blockCount() ? "XHNNUE02" : "XHNNUE01")
                     + " network loaded: " + sourceDesc);
        else if (XH::loaded())
            onVerify(std::string("WARNING EvalFile rejected: ") + loadError
                     + "; retained previous network: " + sourceDesc);
        else
            onVerify(std::string("NNUE network NOT loaded (") + loadError
                     + "); set EvalFile to an XXH weight file.");
    }

    Value evaluate(const Position& pos, AccumulatorStack&, AccumulatorCaches&) const {
        if (!XH::loaded())
            return VALUE_ZERO;
        return XH::evaluate(pos.xh_acc(), pos.side_to_move() == WHITE ? 0 : 1,
                            pos.xh_atk_w(), pos.xh_atk_c());
    }

   private:
    char loadError[128]  = {};
    char sourceDesc[256] = "none";  // char[]: Network must stay trivially copyable (shm)
};

}  // namespace Stockfish::Eval::NNUE

template<>
struct std::hash<Stockfish::Eval::NNUE::Network> {
    std::size_t operator()(const Stockfish::Eval::NNUE::Network&) const noexcept {
        return 0x58484e4e5545ULL;  // "XHNNUE"
    }
};

#endif
