// Internals shared by the files of x/yaml that aren't libyaml's.
#pragma once

#include <gopp/yaml.hpp>

#include "yamlh.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace gopp::yaml::detail {

// resolve.go
std::optional<time::Time> parseTimestamp(std::string_view s);
string encodeBase64(std::string_view s);

// Go's parser in decode.go: produces a node tree out of a libyaml event
// stream.
class parser {
public:
    yaml_parser_t parser_;
    yaml_event_t event;
    Node* doc = nullptr;
    std::unordered_map<string, ptr<Node>> anchors;
    bool doneInit = false;
    bool textless = false;
    // The input of newParser, which the libyaml parser reads.
    std::string input;

    void init();
    void destroy();
    void expect(yaml_event_type_t e);
    yaml_event_type_t peek();
    [[noreturn]] void fail();
    void anchor(Node* n, const std::string& anchor);
    ptr<Node> parse();
    ptr<Node> node(Kind kind, std::string_view defaultTag, std::string_view tag, std::string_view value);
    Node* parseChild(Node* parent);
    ptr<Node> document();
    ptr<Node> alias();
    ptr<Node> scalar();
    ptr<Node> sequence();
    ptr<Node> mapping();
};

}  // namespace gopp::yaml::detail
