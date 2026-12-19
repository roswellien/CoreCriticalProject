#pragma once

#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "gamez/zutil/zutl_path.h"
#include "mech3/mech_names.h"

namespace mech3 {
struct StockShare {
    std::string mech, kind, slot, stock;
};
constexpr const char *kStockShareFile = "zbd/mech-stock-shares.json";

// One snapshot per mount. Registry errors refuse that root's added rows, never
// change a stock name. The checker uses the same parser and native readers.
std::vector<StockShare> read_stock_shares(const std::filesystem::path &root);
std::string check_stock_shares(const std::filesystem::path &root,
                               const std::vector<std::string> &stock_roots,
                               std::vector<StockShare> *validated = nullptr);
void clear_stock_shares(const std::vector<std::string> &stock_roots);
void take_stock_shares(const std::vector<StockShare> &shares, const std::string &mech);
std::string stock_share_target(int roster, const std::string &kind, const std::string &slot);
std::vector<std::string> stock_share_targets(const std::string &kind);
std::string stock_share_gameplay_part(const std::filesystem::path &root);

// Stock means only the admitted patch/install roots, with no profile write
// directory, gameplay mounts, loose overlays or cwd search. Scoped synchronous
// native reads restore the mounts on every exit; no file handles escape this scope.
class StockReadScope {
  public:
    StockReadScope();
    explicit StockReadScope(const std::vector<std::string> &roots);
    ~StockReadScope();
    StockReadScope(const StockReadScope &) = delete;
    StockReadScope &operator=(const StockReadScope &) = delete;

  private:
    zutl::Mounts saved_;
};
std::string stock_file(const char *logical);

// All families and declaration validation use this resolution policy. A null
// result without a declaration retains the family's original fallback.
// Callers that only need the resource may omit the refusal output.
template <class LoadOwn, class LoadStock>
auto resolve_stock_share(const std::string &target, const std::string &label,
                         const std::string &own, LoadOwn load_own, LoadStock load_stock,
                         bool *refused) -> decltype(load_own(own.c_str())) {
    auto resource = load_own(own.c_str());
    if (resource || target.empty())
        return resource;
    resource = load_stock(target.c_str());
    if (!resource) {
        std::printf("mw3: stock share refused: %s -> %s: stock target unavailable\n", label.c_str(),
                    target.c_str());
        if (refused)
            *refused = true;
    }
    return resource;
}
template <class LoadOwn, class LoadStock>
auto resolve_mech_resource(int roster, const std::string &kind, const std::string &slot,
                           const std::string &own, LoadOwn load_own, LoadStock load_stock,
                           bool *refused) -> decltype(load_own(own.c_str())) {
    return resolve_stock_share(stock_share_target(roster, kind, slot),
                               "mech " + std::string(mech_name(roster)) + " " + kind + "." + slot,
                               own, load_own, load_stock, refused);
}
} // namespace mech3
