#include "RWConfig.hpp"

#include <iostream>

#include <rw/debug.hpp>

#ifndef RW_NO_BOOST
#include <boost/property_tree/ini_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#else
#include <cstring>
#include <fstream>
#include <sstream>
#endif

#ifdef RW_WINDOWS
#include <Shlobj.h>
#include <winerror.h>

#include <platform/RWWindows.hpp>
#endif

#ifndef RW_NO_BOOST
namespace po = boost::program_options;
namespace pt = boost::property_tree;

namespace {

po::options_description build_options() {
    std::array<po::options_description, RWArgumentParser::Category::COUNT_> descriptions =
    {{
         po::options_description{"Configuration options"},
         po::options_description{"Game actions"},
         po::options_description{"Input options"},
         po::options_description{"Window options"},
         po::options_description{"Developer options"},
         po::options_description{"General options"},
    }};
#define RWARG(_RW_TYPE, _RW_NAME, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP)                                     \
    do {                                                                                                                \
        auto option_builder = descriptions[RWArgumentParser::Category::_RW_CATEGORY].add_options();                     \
        if constexpr (std::is_same_v<bool, _RW_TYPE>) {                                                                 \
            option_builder(_RW_ARGMASK, _RW_HELP);                                                                      \
        } else {                                                                                                        \
            option_builder(_RW_ARGMASK, po::value<_RW_TYPE>()->value_name(_RW_ARGMETA), _RW_HELP);                      \
        }                                                                                                               \
    } while (0);
#define RWCONFIGARG(_RW_TYPE, _RW_NAME, _RW_DEFAULT, _RW_CONFPATH, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP)    \
    RWARG(_RW_TYPE, _RW_NAME, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP)
#define RWARG_OPT(_RW_TYPE, _RW_NAME, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP)                                 \
    RWARG(_RW_TYPE, _RW_NAME, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP)

#include "RWConfig.inc"

#undef RWARG_OPT
#undef RWCONFIGARG
#undef RWARG

    auto& description = descriptions[0];
    for (auto i = 1u; i < descriptions.size(); ++i) {
        description.add(descriptions[i]);
    }
    return description;
}

}

RWArgumentParser::RWArgumentParser() : _desc(build_options()) {
}

namespace {

constexpr std::string_view arg_mask_to_key(std::string_view v) {
    size_t maxstart = 0u, maxsize = 0u;
    size_t start = 0u;
    size_t end = 0u;
    while (start < v.size()) {
        end = v.find(",", start);
        if (end == std::string_view::npos) {
            end = v.size();
        }
        if ((end - start) > maxsize) {
            maxstart = start;
            maxsize = end - start;
        }
        start = end + 1;
    }
    return v.substr(maxstart, maxsize);
}

template <typename T>
std::optional<T> vm_get_opt_argmask(const po::variables_map& vm, const std::string_view& argmask) {
    const std::string key{arg_mask_to_key(argmask)};
    auto it = vm.find(key);
    if (it != vm.end()) {
        return it->second.as<T>();
    }
    return std::nullopt;
}

template <>
std::optional<bool> vm_get_opt_argmask<bool>(const po::variables_map& vm, const std::string_view& argmask) {
    const std::string key{arg_mask_to_key(argmask)};
    auto it = vm.find(key);
    if (it != vm.end()) {
        return true;
    }
    return std::nullopt;
}

bool vm_get_argmask(const po::variables_map& vm, const std::string_view& argmask) {
    auto val = vm_get_opt_argmask<bool>(vm, argmask);
    return val.has_value() && *val;
}
}

std::optional<RWArgConfigLayer> RWArgumentParser::parseArguments(int argc, const char* argv[]) const {
    po::variables_map vm;
    try {
        if (argc != 0) {
            po::command_line_parser parser(argc, argv);
            parser.options(_desc);
            parser.positional(po::positional_options_description{});
            parser.style(po::command_line_style::unix_style & (~po::command_line_style::allow_guessing));
            po::store(parser.run(), vm);
        }
        po::notify(vm);
    } catch (po::error& ex) {
        std::cerr << "Error parsing arguments: " << ex.what() << '\n';
        return std::nullopt;
    } catch (boost::exception& ex) {
        std::cerr << "A boost::exception object was thrown (bug in Boost.Program_options?).\n";
        std::cerr << "unknown error\n";
        return std::nullopt;
    }
    RWArgConfigLayer layer;

#define RWARG(_RW_TYPE, _RW_NAME, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP)                                     \
    do {                                                                                                                \
        layer._RW_NAME = vm_get_argmask(vm, _RW_ARGMASK);                                                               \
    } while (0);
#define RWCONFIGARG(_RW_TYPE, _RW_NAME, _RW_DEFAULT, _RW_CONFPATH, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP)    \
    RWARG_OPT(_RW_TYPE, _RW_NAME, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP)
#define RWARG_OPT(_RW_TYPE, _RW_NAME, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP)                                 \
    do {                                                                                                                \
        layer._RW_NAME = vm_get_opt_argmask<_RW_TYPE>(vm, _RW_ARGMASK);                                                 \
    } while (0);

#include "RWConfig.inc"

#undef RWARG_OPT
#undef RWCONFIGARG
#undef RWARG

    if (layer.noconfig && layer.configPath.has_value()) {
        std::cerr << "Cannot set config path and noconfig at the same time.\n";
        return std::nullopt;
    }

    return layer;
}

std::ostream& RWArgumentParser::printHelp(std::ostream &os) const {
    return os << _desc;
}

#else

// Without Boost: --name value, --name=value, -x value; flags take no value.
namespace {

/// The names in an argmask such as "width,w": the long one and the short one.
bool argmask_matches(std::string_view mask, std::string_view arg) {
    size_t start = 0;
    while (start <= mask.size()) {
        size_t end = mask.find(',', start);
        if (end == std::string_view::npos) end = mask.size();
        if (mask.substr(start, end - start) == arg) return true;
        start = end + 1;
    }
    return false;
}

template <typename T>
bool convert_arg(const std::string& s, T& out) {
    std::istringstream is(s);
    is >> out;
    return !is.fail();
}

template <>
bool convert_arg<std::string>(const std::string& s, std::string& out) {
    out = s;
    return true;
}

/// Sets dst (a T or an optional T) from the flag or its value.
template <typename T, typename Dst>
bool take_arg(Dst& dst, const std::string& arg, bool hasValue, std::string value,
              int& i, int argc, const char* argv[]) {
    if constexpr (std::is_same_v<bool, T>) {
        dst = true;
    } else {
        if (!hasValue) {
            if (i + 1 >= argc) {
                std::cerr << "Error parsing arguments: " << arg << " needs a value\n";
                return false;
            }
            value = argv[++i];
        }
        T v{};
        if (!convert_arg(value, v)) {
            std::cerr << "Error parsing arguments: bad value for " << arg << '\n';
            return false;
        }
        dst = v;
    }
    return true;
}

}  // namespace

RWArgumentParser::RWArgumentParser() = default;

std::optional<RWArgConfigLayer> RWArgumentParser::parseArguments(int argc, const char* argv[]) const {
    RWArgConfigLayer layer;
#define RWARG(_RW_TYPE, _RW_NAME, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP) \
    layer._RW_NAME = {};
#define RWARG_OPT(...)
#define RWCONFIGARG(...)
#include "RWConfig.inc"
#undef RWARG_OPT
#undef RWCONFIGARG
#undef RWARG

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        std::string value;
        bool hasValue = false;
        if (arg.rfind("--", 0) == 0) {
            arg = arg.substr(2);
            auto eq = arg.find('=');
            if (eq != std::string::npos) {
                value = arg.substr(eq + 1);
                arg = arg.substr(0, eq);
                hasValue = true;
            }
        } else if (arg.size() == 2 && arg[0] == '-') {
            arg = arg.substr(1);
        } else {
            std::cerr << "Error parsing arguments: unexpected " << arg << '\n';
            return std::nullopt;
        }
        bool matched = false;
#define RW_TAKE_ARG(_RW_TYPE, _RW_NAME, _RW_ARGMASK)                                   \
    if (!matched && argmask_matches(_RW_ARGMASK, arg)) {                               \
        matched = true;                                                                \
        if (!take_arg<_RW_TYPE>(layer._RW_NAME, arg, hasValue, value, i, argc, argv)) { \
            return std::nullopt;                                                       \
        }                                                                              \
    }
#define RWARG(_RW_TYPE, _RW_NAME, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP) \
    RW_TAKE_ARG(_RW_TYPE, _RW_NAME, _RW_ARGMASK)
#define RWARG_OPT(_RW_TYPE, _RW_NAME, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP) \
    RW_TAKE_ARG(_RW_TYPE, _RW_NAME, _RW_ARGMASK)
#define RWCONFIGARG(_RW_TYPE, _RW_NAME, _RW_DEFAULT, _RW_CONFPATH, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP) \
    RW_TAKE_ARG(_RW_TYPE, _RW_NAME, _RW_ARGMASK)
#include "RWConfig.inc"
#undef RWCONFIGARG
#undef RWARG_OPT
#undef RWARG
#undef RW_TAKE_ARG
        if (!matched) {
            std::cerr << "Error parsing arguments: unknown option " << arg << '\n';
            return std::nullopt;
        }
    }

    if (layer.noconfig && layer.configPath.has_value()) {
        std::cerr << "Cannot set config path and noconfig at the same time.\n";
        return std::nullopt;
    }
    return layer;
}

std::ostream& RWArgumentParser::printHelp(std::ostream &os) const {
#define RWARG(_RW_TYPE, _RW_NAME, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP) \
    os << "  " << _RW_ARGMASK << "  " << _RW_HELP << '\n';
#define RWARG_OPT(...) RWARG(__VA_ARGS__)
#define RWCONFIGARG(_RW_TYPE, _RW_NAME, _RW_DEFAULT, _RW_CONFPATH, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP) \
    RWARG(_RW_TYPE, _RW_NAME, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP)
#include "RWConfig.inc"
#undef RWCONFIGARG
#undef RWARG_OPT
#undef RWARG
    return os;
}

#endif  // RW_NO_BOOST

RWConfigLayer buildDefaultConfigLayer() {
    RWConfigLayer layer;

#define RWARG(...)
#define RWCONFIGARG(_RW_TYPE, _RW_NAME, _RW_DEFAULT, _RW_CONFPATH, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP)    \
    layer._RW_NAME = _RW_DEFAULT;
#define RWARG_OPT(...)
#include "RWConfig.inc"
#undef RWARG_OPT
#undef RWCONFIGARG
#undef RWARG

    return layer;
}

static constexpr auto kConfigDirectoryName = "OpenRW";

std::filesystem::path RWConfigParser::getDefaultConfigPath() {
#if defined(RW_LINUX) || defined(RW_FREEBSD) || defined(RW_NETBSD) || \
    defined(RW_OPENBSD)
    char *config_home = getenv("XDG_CONFIG_HOME");
    if (config_home != nullptr) {
        return std::filesystem::path(config_home) / kConfigDirectoryName;
    }
    char *home = getenv("HOME");
    if (home != nullptr) {
        return std::filesystem::path(home) / ".config/" / kConfigDirectoryName;
    }

#elif defined(RW_OSX)
    char *home = getenv("HOME");
    if (home)
        return std::filesystem::path(home) / "Library/Preferences/" / kConfigDirectoryName;

#elif defined(RW_WINDOWS)
    wchar_t *widePath;
    auto res = SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_DEFAULT,
                                    nullptr, &widePath);
    if (SUCCEEDED(res)) {
        auto utf8Path = wideStringToACP(widePath);
        return std::filesystem::path(utf8Path) / kConfigDirectoryName;
    }
#else
    return std::filesystem::path();
#endif

    // Well now we're stuck.
    RW_ERROR("No default config path found.");
    return std::filesystem::path();
}

#ifndef RW_NO_BOOST
namespace {

void flatten_ptree_recursive(std::map<std::string, std::string> &map, const std::string &subkey, const pt::ptree &ptree) {
    for (const auto &[name, content] : ptree) {
        auto key = subkey + "." + name;
        map[key] = content.data();
        flatten_ptree_recursive(map, subkey + "." + name, content);
    }
}
std::map<std::string, std::string> flatten_ptree(const pt::ptree &ptree) {
    std::map<std::string, std::string> result;
    for (const auto &[name, content] : ptree) {
        flatten_ptree_recursive(result, name, content);
    }
    return result;
}

std::string stripComments(const std::string &str) {
    auto s = std::string(str, 0, str.find_first_of(";#"));
    return s.erase(s.find_last_not_of(" \n\r\t") + 1);
}

template <typename T>
struct Translator {
};

template <>
struct Translator<std::string> {
    using internal_type = std::string;
    using external_type = std::string;
    boost::optional<external_type> get_value(const internal_type &str) {
        return stripComments(str);
    }
    boost::optional<internal_type> put_value(const external_type &str) {
        return str;
    }
};

template <>
struct Translator<bool> {
    using internal_type = std::string;
    using external_type = bool;
    boost::optional<external_type> get_value(const internal_type &str) {
        boost::optional<external_type> res;
        try {
            res = std::stoi(stripComments(str)) != 0;
        } catch (std::invalid_argument &) {
        }
        return res;
    }
    boost::optional<internal_type> put_value(const external_type &b) {
        return internal_type(b ? "1" : "0");
    }
};

template <>
struct Translator<int> {
    using internal_type = std::string;
    using external_type = int;
    boost::optional<external_type> get_value(const internal_type &str) {
        boost::optional<external_type> res;
        try {
            res = std::stoi(stripComments(str));
        } catch (std::invalid_argument &) {
        }
        return res;
    }
    boost::optional<internal_type> put_value(const external_type &i) {
        return std::to_string(i);
    }
};

template <>
struct Translator<float> {
    using internal_type = std::string;
    using external_type = float;
    boost::optional<external_type> get_value(const internal_type &str) {
        boost::optional<external_type> res;
        try {
            res = std::stof(stripComments(str));
        } catch (std::invalid_argument &) {
        }
        return res;
    }
    boost::optional<internal_type> put_value(const external_type &f) {
        return std::to_string(f);
    }
};

class TreeParser {
    template <typename T>
    using TGetFunction = std::function<const std::optional<T>(const RWConfigLayer &)>;
    template <typename T>
    using TSetFunction = std::function<void(RWConfigLayer &, const std::optional<T> &)>;
public:
    TreeParser() = default;
    template <typename T, typename TString, typename TGetFunc = TGetFunction<T>, typename TSetFunc = TSetFunction<T>>
    void add_option(TString &&key, TGetFunc &&getFunc, TSetFunc &&setFunc) {
        _itemParsers.emplace_back(
            std::make_unique<TreeItemParserImpl<T>>(
                std::forward<TString>(key), std::forward<TGetFunc>(getFunc), std::forward<TSetFunc>(setFunc)));
    }
    RWConfigLayer to_layer(const pt::ptree &ptree, RWConfigParser::ParseResult &parseResult) const {
        RWConfigLayer layer;
        auto flattened_ptree = flatten_ptree(ptree);
        for (const auto &itemParser : _itemParsers) {
            try {
                itemParser->to_layer(layer, ptree);
                flattened_ptree.erase(itemParser->key());
            } catch (pt::ptree_bad_path &) {
                // bad path -> not found -> no-op / std::nullopt
            } catch (pt::ptree_bad_data &) {
                parseResult.failInvalidData(itemParser->key());
            }
        }
        parseResult.setUnknownData(flattened_ptree);
        return layer;
    }

pt::ptree to_ptree(const RWConfigLayer &layer, RWConfigParser::ParseResult &parseResult) const {
        pt::ptree ptree;
        for (const auto &itemParser : _itemParsers) {
            try {
                itemParser->to_ptree(ptree, layer);
            } catch (pt::ptree_bad_path &) {
                // bad path -> path has wrong format
                parseResult.failInvalidData(itemParser->key());
            } catch (pt::ptree_bad_data &) {
                parseResult.failInvalidData(itemParser->key());
            }
        }
        return ptree;
    }
private:
    class TreeItemParser {
    protected:
        const std::string _key;
        template <typename TString>
        TreeItemParser(TString &&key) : _key(key) {}
    public:
        virtual ~TreeItemParser() = default;
        virtual void to_layer(RWConfigLayer &layer, const pt::ptree &ptree) const = 0;
        virtual void to_ptree(pt::ptree &ptree, const RWConfigLayer &layer) const = 0;
        const std::string &key() const {
            return _key;
        }
    };
    template <typename T>
    class TreeItemParserImpl : public TreeItemParser {
    public:
        template <typename TString>
        TreeItemParserImpl(TString &&key, TGetFunction<T> &&getFunction, TSetFunction<T> &&setFunction)
            : TreeItemParser(std::forward<TString>(key))
            , _getFunction(getFunction)
            , _setFunction(setFunction) {
        }
        ~TreeItemParserImpl() override = default;
        TGetFunction<T> _getFunction;
        TSetFunction<T> _setFunction;
        void to_layer(RWConfigLayer &layer, const pt::ptree &ptree) const override {
            Translator<T> translator{};
            auto value = ptree.get<T>(_key, translator);
            auto stl_optional = std::optional<T>(value);
            _setFunction(layer, stl_optional);
        }
        void to_ptree(pt::ptree &ptree, const RWConfigLayer &layer) const override {
            Translator<T> translator{};
            const auto stl_optional = _getFunction(layer);
            if (stl_optional.has_value()) {
                T value = *stl_optional;
                ptree.put(_key, value, translator);
            }
        }
    };
    std::vector<std::unique_ptr<TreeItemParser>> _itemParsers;
};

TreeParser buildTreeParser() {
    TreeParser treeParser;
#define RWCONFIGARG(_RW_TYPE, _RW_NAME, _RW_DEFAULT, _RW_CONFPATH, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP)        \
    treeParser.add_option<_RW_TYPE>(                                                                                        \
        _RW_CONFPATH,                                                                                                       \
        [](const RWConfigLayer &layer) {return layer._RW_NAME;},                                                            \
        [](RWConfigLayer &layer, const std::optional<_RW_TYPE> &value) {layer._RW_NAME = value;}                            \
    );
#define RWARG(...)
#define RWARG_OPT(...)

#include "RWConfig.inc"

#undef RWCONFIGARG
#undef RWARG
#undef RWARG_OPT
    return treeParser;
}

}

std::tuple<RWConfigLayer, RWConfigParser::ParseResult> RWConfigParser::loadFile(const std::filesystem::path &path) const {
    ParseResult parseResult(path.string(), "<internal>");

    auto treeParser = buildTreeParser();

    RWConfigLayer layer;
    try {
        pt::ptree ptree;
        pt::read_ini(path.string(), ptree);
        layer = treeParser.to_layer(ptree, parseResult);
    } catch (pt::ini_parser_error &e) {
        // Catches illegal input files (nonsensical input, duplicate keys)
        parseResult.failInputFile(e.line(), e.message());
        RW_MESSAGE(e.what());
    }

    if (parseResult.type() == ParseResult::UNINITIALIZED) {
        parseResult.markGood();
    }

    return std::make_tuple(layer, parseResult);
}

RWConfigParser::ParseResult RWConfigParser::saveFile(const std::filesystem::path &path,
        const RWConfigLayer &layer, const std::map<std::string, std::string> &extra) const {
    ParseResult parseResult("<internal>", path.string());

    auto treeParser = buildTreeParser();

    try {
        auto ptree = treeParser.to_ptree(layer, parseResult);
        for (const auto &[key, value] : extra) {
            if (ptree.count(key) != 0u) {
                parseResult.failInvalidData(key);
            }
            ptree.put(key, value);
        }
        pt::write_ini(path.string(), ptree);
    } catch (pt::ini_parser_error &e) {
        parseResult.failOutputFile(e.line(), e.message());
    }

    if (parseResult.type() == ParseResult::UNINITIALIZED) {
        parseResult.markGood();
    }

    return parseResult;
}

RWConfigParser::ParseResult RWConfigParser::saveFile(const std::filesystem::path &path, const RWConfigLayer &layer) const {
    ParseResult parseResult("<internal>", path.string());

    auto treeParser = buildTreeParser();

    try {
        auto ptree = treeParser.to_ptree(layer, parseResult);
        pt::write_ini(path.string(), ptree);
    } catch (pt::ini_parser_error &e) {
        parseResult.failOutputFile(e.line(), e.message());
    }

    if (parseResult.type() == ParseResult::UNINITIALIZED) {
        parseResult.markGood();
    }

    return parseResult;
}

std::tuple<std::string, RWConfigParser::ParseResult> RWConfigParser::layerToString(const RWConfigLayer &layer) const {
    ParseResult parseResult("<internal>", "<string>");

    auto treeParser = buildTreeParser();

    std::string result;
    try {
        auto ptree = treeParser.to_ptree(layer, parseResult);
        std::ostringstream oss;
        pt::write_ini(oss, ptree);
        result = oss.str();
    } catch (pt::ini_parser_error &e) {
        parseResult.failOutputFile(e.line(), e.message());
    }

    if (parseResult.type() == ParseResult::UNINITIALIZED) {
        parseResult.markGood();
    }

    return std::make_tuple(result, parseResult);
}

#else

// Without Boost: a flat INI reader and writer for the RWCONFIGARG keys
// ("section.key"); other keys are kept as unknown data.
namespace {

std::string trim(const std::string& s) {
    auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

std::string stripComments(const std::string &str) {
    auto s = std::string(str, 0, str.find_first_of(";#"));
    return trim(s);
}

template <typename T>
bool from_ini(const std::string& s, T& out) {
    try {
        if constexpr (std::is_same_v<T, std::string>) {
            out = stripComments(s);
        } else if constexpr (std::is_same_v<T, bool>) {
            out = std::stoi(stripComments(s)) != 0;
        } else if constexpr (std::is_same_v<T, int>) {
            out = std::stoi(stripComments(s));
        } else {
            out = std::stof(stripComments(s));
        }
    } catch (std::exception&) {
        return false;
    }
    return true;
}

template <typename T>
std::string to_ini(const T& v) {
    if constexpr (std::is_same_v<T, std::string>) {
        return v;
    } else if constexpr (std::is_same_v<T, bool>) {
        return v ? "1" : "0";
    } else {
        return std::to_string(v);
    }
}

bool read_ini(std::istream& in, std::map<std::string, std::string>& out,
              size_t& errLine, std::string& err) {
    std::string line, section;
    size_t n = 0;
    while (std::getline(in, line)) {
        ++n;
        std::string t = trim(line);
        if (t.empty() || t[0] == ';' || t[0] == '#') continue;
        if (t[0] == '[') {
            auto e = t.find(']');
            if (e == std::string::npos) {
                errLine = n;
                err = "unmatched '['";
                return false;
            }
            section = trim(t.substr(1, e - 1));
            continue;
        }
        auto eq = t.find('=');
        if (eq == std::string::npos) {
            errLine = n;
            err = "'=' character not found in line";
            return false;
        }
        std::string key = trim(t.substr(0, eq));
        if (!section.empty()) key = section + "." + key;
        if (out.count(key)) {
            errLine = n;
            err = "duplicate key name";
            return false;
        }
        out[key] = trim(t.substr(eq + 1));
    }
    return true;
}

void write_ini(std::ostream& os, const std::map<std::string, std::string>& kv) {
    std::string section = "\x01";
    for (const auto& [key, value] : kv) {
        auto dot = key.find('.');
        std::string sec = dot == std::string::npos ? "" : key.substr(0, dot);
        std::string name = dot == std::string::npos ? key : key.substr(dot + 1);
        if (sec != section) {
            if (section != "\x01") os << '\n';
            if (!sec.empty()) os << '[' << sec << "]\n";
            section = sec;
        }
        os << name << '=' << value << '\n';
    }
}

std::map<std::string, std::string> layer_to_map(const RWConfigLayer& layer) {
    std::map<std::string, std::string> kv;
#define RWCONFIGARG(_RW_TYPE, _RW_NAME, _RW_DEFAULT, _RW_CONFPATH, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP) \
    if (layer._RW_NAME.has_value()) kv[_RW_CONFPATH] = to_ini<_RW_TYPE>(*layer._RW_NAME);
#define RWARG(...)
#define RWARG_OPT(...)
#include "RWConfig.inc"
#undef RWARG_OPT
#undef RWARG
#undef RWCONFIGARG
    return kv;
}

}  // namespace

std::tuple<RWConfigLayer, RWConfigParser::ParseResult> RWConfigParser::loadFile(const std::filesystem::path &path) const {
    ParseResult parseResult(path.string(), "<internal>");
    RWConfigLayer layer;
    std::ifstream in(path);
    std::map<std::string, std::string> kv;
    size_t errLine = 0;
    std::string err;
    if (!in) {
        parseResult.failInputFile(0, "cannot open file");
    } else if (!read_ini(in, kv, errLine, err)) {
        parseResult.failInputFile(errLine, err);
    } else {
#define RWCONFIGARG(_RW_TYPE, _RW_NAME, _RW_DEFAULT, _RW_CONFPATH, _RW_CATEGORY, _RW_ARGMASK, _RW_ARGMETA, _RW_HELP) \
        if (auto it = kv.find(_RW_CONFPATH); it != kv.end()) {                                                \
            _RW_TYPE v{};                                                                                     \
            if (from_ini<_RW_TYPE>(it->second, v)) {                                                          \
                layer._RW_NAME = v;                                                                           \
            } else {                                                                                          \
                parseResult.failInvalidData(_RW_CONFPATH);                                                    \
            }                                                                                                 \
            kv.erase(it);                                                                                     \
        }
#define RWARG(...)
#define RWARG_OPT(...)
#include "RWConfig.inc"
#undef RWARG_OPT
#undef RWARG
#undef RWCONFIGARG
        parseResult.setUnknownData(kv);
    }
    if (parseResult.type() == ParseResult::UNINITIALIZED) {
        parseResult.markGood();
    }
    return std::make_tuple(layer, parseResult);
}

RWConfigParser::ParseResult RWConfigParser::saveFile(const std::filesystem::path &path,
        const RWConfigLayer &layer, const std::map<std::string, std::string> &extra) const {
    ParseResult parseResult("<internal>", path.string());
    auto kv = layer_to_map(layer);
    for (const auto &[key, value] : extra) {
        if (kv.count(key) != 0u) {
            parseResult.failInvalidData(key);
        }
        kv[key] = value;
    }
    std::ofstream os(path);
    if (!os) {
        parseResult.failOutputFile(0, "cannot open file");
    } else {
        write_ini(os, kv);
    }
    if (parseResult.type() == ParseResult::UNINITIALIZED) {
        parseResult.markGood();
    }
    return parseResult;
}

RWConfigParser::ParseResult RWConfigParser::saveFile(const std::filesystem::path &path, const RWConfigLayer &layer) const {
    return saveFile(path, layer, {});
}

std::tuple<std::string, RWConfigParser::ParseResult> RWConfigParser::layerToString(const RWConfigLayer &layer) const {
    ParseResult parseResult("<internal>", "<string>");
    std::ostringstream oss;
    write_ini(oss, layer_to_map(layer));
    parseResult.markGood();
    return std::make_tuple(oss.str(), parseResult);
}

#endif  // RW_NO_BOOST

RWConfigParser::ParseResult::ParseResult(const std::string &source, const std::string &destination)
    : m_result(ErrorType::UNINITIALIZED)
    , m_inputfilename(source)
    , m_outputfilename(destination) {
}

RWConfigParser::ParseResult::ErrorType RWConfigParser::ParseResult::type() const {
    return this->m_result;
}

bool RWConfigParser::ParseResult::isValid() const {
    return this->type() == ErrorType::GOOD;
}

void RWConfigParser::ParseResult::failInputFile(size_t line,
                                            const std::string &message) {
    this->m_result = ParseResult::ErrorType::INVALIDINPUTFILE;
    this->m_line = line;
    this->m_message = message;
}

void RWConfigParser::ParseResult::markGood() {
    this->m_result = ParseResult::ErrorType::GOOD;
}

void RWConfigParser::ParseResult::failInvalidData(const std::string &key) {
    this->m_result = ParseResult::ErrorType::INVALIDCONTENT;
    this->m_keys_invalidData.push_back(key);
}

void RWConfigParser::ParseResult::failOutputFile(size_t line,
                                             const std::string &message) {
    this->m_result = ParseResult::ErrorType::INVALIDOUTPUTFILE;
    this->m_line = line;
    this->m_message = message;
}

const std::vector<std::string> &RWConfigParser::ParseResult::getKeysInvalidData()
    const {
    return this->m_keys_invalidData;
}

std::string RWConfigParser::ParseResult::what() const {
    std::ostringstream oss;
    switch (this->m_result) {
        case ErrorType::UNINITIALIZED:
            oss << "Parsing was skipped or did not finish.";
            break;
        case ErrorType::GOOD:
            oss << "Parsing completed without errors.";
            break;
        case ErrorType::INVALIDINPUTFILE:
            oss << "Error while reading \"" << this->m_inputfilename
                << "\":" << this->m_line << ":\n"
                << this->m_message << ".";
            break;
        case ErrorType::INVALIDOUTPUTFILE:
            oss << "Error while writing \"" << this->m_inputfilename
                << "\":" << this->m_line << ":\n"
                << this->m_message << ".";
            break;
        case ErrorType::INVALIDCONTENT:
            oss << "Error while parsing \"" << this->m_inputfilename << "\".";
            if (!this->m_keys_invalidData.empty()) {
                oss << "\nKeys that contain invalid data:";
                for (auto &key : this->m_keys_invalidData) {
                    oss << "\n - " << key;
                }
            }
            break;
        default:
            oss << "Unknown error.";
            break;
    }
    if (!this->m_unknownData.empty()) {
        oss << "\nUnknown configuration keys:";
        for (const auto &[key, value] : m_unknownData) {
            RW_UNUSED(value);
            oss << "\n - " << key;
        }
    }
    return oss.str();
}

const std::map<std::string, std::string>
    &RWConfigParser::ParseResult::getUnknownData() const {
    return this->m_unknownData;
}

void RWConfigParser::ParseResult::setUnknownData(
    const std::map<std::string, std::string> &unknownData) {
    this->m_unknownData = unknownData;
}
