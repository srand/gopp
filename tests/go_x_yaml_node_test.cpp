// Ported from go.yaml.in/yaml/v3 v3.0.5's node_test.go (Apache License
// 2.0, Copyright (c) 2011-2019 Canonical Ltd), with Go's tables and test
// names: NodeRoundtrip (all 74 cases of nodeTests), SetString,
// NodeEncodeDecode, NodeZeroEncodeDecode and NodeOmitEmpty.
//
// The Node literals of the tables are built with NB, a builder whose
// methods are Node's fields, and saveNode/dropNode as in Go. Go's
// interface{} is yaml::Value. Left out: TestNodeRoundtrip's and
// TestSetString's TZ=UTC setting (no case decodes a time, and nodes keep
// their text), and Go's distinction between a nil and an empty Content,
// which DeepEqual makes and std::vector can't.
#include <gopp/bytes.hpp>
#include <gopp/strings.hpp>
#include <gopp/yaml.hpp>

#include <gtest/gtest.h>

#include <format>
#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace gopp;

namespace {

// A yaml::Node literal: NB().Kind(yaml::ScalarNode).Value("x").Content({...}).
struct NB {
    ptr<yaml::Node> n = make_ptr<yaml::Node>();

    NB& Kind(yaml::Kind k) {
        n->Kind = k;
        return *this;
    }
    NB& Style(yaml::Style s) {
        n->Style = s;
        return *this;
    }
    NB& Tag(std::string_view s) {
        n->Tag = string(s);
        return *this;
    }
    NB& Value(std::string_view s) {
        n->Value = string(s);
        return *this;
    }
    NB& Anchor(std::string_view s) {
        n->Anchor = string(s);
        return *this;
    }
    NB& Alias(ptr<yaml::Node> a) {
        n->Alias = std::move(a);
        return *this;
    }
    NB& Content(std::initializer_list<ptr<yaml::Node>> c) {
        n->Content.assign(c.begin(), c.end());
        return *this;
    }
    NB& HeadComment(std::string_view s) {
        n->HeadComment = string(s);
        return *this;
    }
    NB& LineComment(std::string_view s) {
        n->LineComment = string(s);
        return *this;
    }
    NB& FootComment(std::string_view s) {
        n->FootComment = string(s);
        return *this;
    }
    NB& Line(int l) {
        n->Line = l;
        return *this;
    }
    NB& Column(int c) {
        n->Column = c;
        return *this;
    }
    operator ptr<yaml::Node>() const { return n; }
};

std::map<std::string, ptr<yaml::Node>>& savedNodes() {
    static std::map<std::string, ptr<yaml::Node>> m;
    return m;
}

ptr<yaml::Node> saveNode(const std::string& name, ptr<yaml::Node> node) {
    savedNodes()[name] = node;
    return node;
}

[[maybe_unused]] ptr<yaml::Node> peekNode(const std::string& name) { return savedNodes()[name]; }

ptr<yaml::Node> dropNode(const std::string& name) {
    ptr<yaml::Node> node = savedNodes()[name];
    savedNodes().erase(name);
    return node;
}

// reflect.DeepEqual for nodes: "" if equal, else the first difference.
std::string nodeDiff(const yaml::Node* a, const yaml::Node* b, const std::string& path = "node") {
    if (!a || !b) return a == b ? "" : path + ": one is nil";
    auto str = [](const string& s) { return std::string(strconv::Quote(s.view()).view()); };
    if (a->Kind != b->Kind) return std::format("{}.Kind: {} != {}", path, uint32(a->Kind), uint32(b->Kind));
    if (a->Style != b->Style) return std::format("{}.Style: {} != {}", path, uint32(a->Style), uint32(b->Style));
    if (a->Tag != b->Tag) return path + ".Tag: " + str(a->Tag) + " != " + str(b->Tag);
    if (a->Value != b->Value) return path + ".Value: " + str(a->Value) + " != " + str(b->Value);
    if (a->Anchor != b->Anchor) return path + ".Anchor: " + str(a->Anchor) + " != " + str(b->Anchor);
    if (a->HeadComment != b->HeadComment) return path + ".HeadComment: " + str(a->HeadComment) + " != " + str(b->HeadComment);
    if (a->LineComment != b->LineComment) return path + ".LineComment: " + str(a->LineComment) + " != " + str(b->LineComment);
    if (a->FootComment != b->FootComment) return path + ".FootComment: " + str(a->FootComment) + " != " + str(b->FootComment);
    if (a->Line != b->Line) return std::format("{}.Line: {} != {}", path, a->Line, b->Line);
    if (a->Column != b->Column) return std::format("{}.Column: {} != {}", path, a->Column, b->Column);
    if (std::string d = nodeDiff(a->Alias.get(), b->Alias.get(), path + ".Alias"); !d.empty()) return d;
    if (a->Content.size() != b->Content.size())
        return std::format("{}.Content: len {} != {}", path, a->Content.size(), b->Content.size());
    for (std::size_t i = 0; i < a->Content.size(); i++) {
        if (std::string d = nodeDiff(a->Content[i].get(), b->Content[i].get(), std::format("{}.Content[{}]", path, i)); !d.empty())
            return d;
    }
    return "";
}

ptr<yaml::Node> deepCopyNode(const ptr<yaml::Node>& node, std::map<const yaml::Node*, ptr<yaml::Node>>& cache) {
    if (auto it = cache.find(node.get()); it != cache.end()) return it->second;
    auto copy = make_ptr<yaml::Node>(*node);
    cache[node.get()] = copy;
    copy->Content.clear();
    for (const auto& elem : node->Content) copy->Content.push_back(deepCopyNode(elem, cache));
    if (node->Alias) copy->Alias = deepCopyNode(node->Alias, cache);
    return copy;
}

ptr<yaml::Node> deepCopyNode(const ptr<yaml::Node>& node) {
    std::map<const yaml::Node*, ptr<yaml::Node>> cache;
    return deepCopyNode(node, cache);
}

void fprintCommentSet(std::string& out, const yaml::Node* node) {
    if (node->HeadComment.size() + node->LineComment.size() + node->FootComment.size() > 0) {
        out += std::format("{} / {} / {}", strconv::Quote(node->HeadComment.view()).view(),
                           strconv::Quote(node->LineComment.view()).view(), strconv::Quote(node->FootComment.view()).view());
    }
}

void fprintComments(std::string& out, const yaml::Node* node, const std::string& indent) {
    switch (node->Kind) {
    case yaml::ScalarNode:
        out += std::format("{}<{}> ", indent, node->Value.view());
        fprintCommentSet(out, node);
        out += "\n";
        break;
    case yaml::DocumentNode:
        out += indent + "<DOC> ";
        fprintCommentSet(out, node);
        out += "\n";
        for (const auto& c : node->Content) fprintComments(out, c.get(), indent + "  ");
        break;
    case yaml::MappingNode:
        out += indent + "<MAP> ";
        fprintCommentSet(out, node);
        out += "\n";
        for (std::size_t i = 0; i + 1 < node->Content.size(); i += 2) {
            fprintComments(out, node->Content[i].get(), indent + "  ");
            fprintComments(out, node->Content[i + 1].get(), indent + "  ");
        }
        break;
    case yaml::SequenceNode:
        out += indent + "<SEQ> ";
        fprintCommentSet(out, node);
        out += "\n";
        for (const auto& c : node->Content) fprintComments(out, c.get(), indent + "  ");
        break;
    default: break;
    }
}

struct nodeTest {
    std::string yaml;
    ptr<yaml::Node> node;
};

std::vector<nodeTest> nodeTests() {
    return {
        {
            "null\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Value("null").Tag("!!null").Line(1).Column(1),
            }),
        },
        {
            "[encode]null\n",
            NB(),
        },
        {
            "foo\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Value("foo").Tag("!!str").Line(1).Column(1),
            }),
        },
        {
            "\"foo\"\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Style(yaml::DoubleQuotedStyle).Value("foo").Tag("!!str").Line(1).Column(1),
            }),
        },
        {
            "'foo'\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Style(yaml::SingleQuotedStyle).Value("foo").Tag("!!str").Line(1).Column(1),
            }),
        },
        {
            "!!str 123\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Style(yaml::TaggedStyle).Value("123").Tag("!!str").Line(1).Column(1),
            }),
        },
        // Although the node isn't TaggedStyle, dropping the tag would change the value.
        {
            "[encode]!!binary gIGC\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Value("gIGC").Tag("!!binary").Line(1).Column(1),
            }),
        },
        // Item doesn't have a tag, but needs to be binary encoded due to its content.
        {
            "[encode]!!binary gIGC\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Value("\200\201\202").Line(1).Column(1),
            }),
        },
        // Same, but with strings we can just quote them.
        {
            "[encode]\"123\"\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Value("123").Tag("!!str").Line(1).Column(1),
            }),
        },
        {
            "!tag:something 123\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Style(yaml::TaggedStyle).Value("123").Tag("!tag:something").Line(1).Column(1),
            }),
        },
        {
            "[encode]!tag:something 123\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Value("123").Tag("!tag:something").Line(1).Column(1),
            }),
        },
        {
            "!tag:something {}\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::MappingNode).Style(yaml::TaggedStyle | yaml::FlowStyle).Tag("!tag:something").Line(1).Column(1),
            }),
        },
        {
            "[encode]!tag:something {}\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::MappingNode).Style(yaml::FlowStyle).Tag("!tag:something").Line(1).Column(1),
            }),
        },
        {
            "!tag:something []\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::SequenceNode).Style(yaml::TaggedStyle | yaml::FlowStyle).Tag("!tag:something").Line(1).Column(1),
            }),
        },
        {
            "[encode]!tag:something []\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::SequenceNode).Style(yaml::FlowStyle).Tag("!tag:something").Line(1).Column(1),
            }),
        },
        {
            "''\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Style(yaml::SingleQuotedStyle).Value("").Tag("!!str").Line(1).Column(1),
            }),
        },
        {
            "|\n  foo\n  bar\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Style(yaml::LiteralStyle).Value("foo\nbar\n").Tag("!!str").Line(1).Column(1),
            }),
        },
        {
            "true\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Value("true").Tag("!!bool").Line(1).Column(1),
            }),
        },
        {
            "-10\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Value("-10").Tag("!!int").Line(1).Column(1),
            }),
        },
        {
            "4294967296\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Value("4294967296").Tag("!!int").Line(1).Column(1),
            }),
        },
        {
            "0.1000\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Value("0.1000").Tag("!!float").Line(1).Column(1),
            }),
        },
        {
            "-.inf\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Value("-.inf").Tag("!!float").Line(1).Column(1),
            }),
        },
        {
            ".nan\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Value(".nan").Tag("!!float").Line(1).Column(1),
            }),
        },
        {
            "{}\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::MappingNode).Style(yaml::FlowStyle).Value("").Tag("!!map").Line(1).Column(1),
            }),
        },
        {
            "a: b c\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::MappingNode).Value("").Tag("!!map").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Value("a").Tag("!!str").Line(1).Column(1),
                        NB().Kind(yaml::ScalarNode).Value("b c").Tag("!!str").Line(1).Column(4),
                    }),
            }),
        },
        {
            "a:\n  b: c\n  d: e\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Value("a").Tag("!!str").Line(1).Column(1),
                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(2).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Value("b").Tag("!!str").Line(2).Column(3),
                                NB().Kind(yaml::ScalarNode).Value("c").Tag("!!str").Line(2).Column(6),
                                NB().Kind(yaml::ScalarNode).Value("d").Tag("!!str").Line(3).Column(3),
                                NB().Kind(yaml::ScalarNode).Value("e").Tag("!!str").Line(3).Column(6),
                            }),
                    }),
            }),
        },
        {
            "a:\n  - b: c\n    d: e\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Value("a").Tag("!!str").Line(1).Column(1),
                        NB().Kind(yaml::SequenceNode).Tag("!!seq").Line(2).Column(3).Content({
                                NB().Kind(yaml::MappingNode).Tag("!!map").Line(2).Column(5).Content({
                                        NB().Kind(yaml::ScalarNode).Value("b").Tag("!!str").Line(2).Column(5),
                                        NB().Kind(yaml::ScalarNode).Value("c").Tag("!!str").Line(2).Column(8),
                                        NB().Kind(yaml::ScalarNode).Value("d").Tag("!!str").Line(3).Column(5),
                                        NB().Kind(yaml::ScalarNode).Value("e").Tag("!!str").Line(3).Column(8),
                                    }),
                            }),
                    }),
            }),
        },
        {
            "a: # AI\n  - b\nc:\n  - d\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("a").LineComment("# AI").Line(1).Column(1),
                        NB().Kind(yaml::SequenceNode).Tag("!!seq").Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("b").Line(2).Column(5),
                            }).Line(2).Column(3),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("c").Line(3).Column(1),
                        NB().Kind(yaml::SequenceNode).Tag("!!seq").Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("d").Line(4).Column(5),
                            }).Line(4).Column(3),
                    }),
            }),
        },
        {
            "[decode]a:\n  # HM\n  - # HB1\n    # HB2\n    b: # IB\n      c # IC\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Style(yaml::Style(0x0)).Tag("!!str").Value("a").Line(1).Column(1),
                        NB().Kind(yaml::SequenceNode).Tag("!!seq").Line(3).Column(3).Content({
                                NB().Kind(yaml::MappingNode).Tag("!!map").HeadComment("# HM").Line(5).Column(5).Content({
                                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("b").HeadComment("# HB1\n# HB2").LineComment("# IB").Line(5).Column(5),
                                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("c").LineComment("# IC").Line(6).Column(7),
                                    }),
                            }),
                    }),
            }),
        },
        // When encoding the value above, it loses b's inline comment.
        {
            "[encode]a:\n  # HM\n  - # HB1\n    # HB2\n    b: c # IC\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Style(yaml::Style(0x0)).Tag("!!str").Value("a").Line(1).Column(1),
                        NB().Kind(yaml::SequenceNode).Tag("!!seq").Line(3).Column(3).Content({
                                NB().Kind(yaml::MappingNode).Tag("!!map").HeadComment("# HM").Line(5).Column(5).Content({
                                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("b").HeadComment("# HB1\n# HB2").LineComment("# IB").Line(5).Column(5),
                                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("c").LineComment("# IC").Line(6).Column(7),
                                    }),
                            }),
                    }),
            }),
        },
        // Multiple cases of comment inlining next to mapping keys.
        {
            "a: | # IA\n  str\nb: >- # IB\n  str\nc: # IC\n  - str\nd: # ID\n  str:\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("a").Line(1).Column(1),
                        NB().Kind(yaml::ScalarNode).Style(yaml::LiteralStyle).Tag("!!str").Value("str\n").LineComment("# IA").Line(1).Column(4),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("b").Line(3).Column(1),
                        NB().Kind(yaml::ScalarNode).Style(yaml::FoldedStyle).Tag("!!str").Value("str").LineComment("# IB").Line(3).Column(4),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("c").LineComment("# IC").Line(5).Column(1),
                        NB().Kind(yaml::SequenceNode).Tag("!!seq").Line(6).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("str").Line(6).Column(5),
                            }),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("d").LineComment("# ID").Line(7).Column(1),
                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(8).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("str").Line(8).Column(3),
                                NB().Kind(yaml::ScalarNode).Tag("!!null").Line(8).Column(7),
                            }),
                    }),
            }),
        },
        // Indentless sequence.
        {
            "[decode]a:\n# HM\n- # HB1\n  # HB2\n  b: # IB\n    c # IC\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("a").Line(1).Column(1),
                        NB().Kind(yaml::SequenceNode).Tag("!!seq").Line(3).Column(1).Content({
                                NB().Kind(yaml::MappingNode).Tag("!!map").HeadComment("# HM").Line(5).Column(3).Content({
                                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("b").HeadComment("# HB1\n# HB2").LineComment("# IB").Line(5).Column(3),
                                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("c").LineComment("# IC").Line(6).Column(5),
                                    }),
                            }),
                    }),
            }),
        },
        {
            "- a\n- b\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::SequenceNode).Value("").Tag("!!seq").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Value("a").Tag("!!str").Line(1).Column(3),
                        NB().Kind(yaml::ScalarNode).Value("b").Tag("!!str").Line(2).Column(3),
                    }),
            }),
        },
        {
            "- a\n- - b\n  - c\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::SequenceNode).Tag("!!seq").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Value("a").Tag("!!str").Line(1).Column(3),
                        NB().Kind(yaml::SequenceNode).Tag("!!seq").Line(2).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Value("b").Tag("!!str").Line(2).Column(5),
                                NB().Kind(yaml::ScalarNode).Value("c").Tag("!!str").Line(3).Column(5),
                            }),
                    }),
            }),
        },
        {
            "[a, b]\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::SequenceNode).Style(yaml::FlowStyle).Value("").Tag("!!seq").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Value("a").Tag("!!str").Line(1).Column(2),
                        NB().Kind(yaml::ScalarNode).Value("b").Tag("!!str").Line(1).Column(5),
                    }),
            }),
        },
        {
            "- a\n- [b, c]\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::SequenceNode).Tag("!!seq").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Value("a").Tag("!!str").Line(1).Column(3),
                        NB().Kind(yaml::SequenceNode).Tag("!!seq").Style(yaml::FlowStyle).Line(2).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Value("b").Tag("!!str").Line(2).Column(4),
                                NB().Kind(yaml::ScalarNode).Value("c").Tag("!!str").Line(2).Column(7),
                            }),
                    }),
            }),
        },
        {
            "a: &x 1\nb: &y 2\nc: *x\nd: *y\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::MappingNode).Line(1).Column(1).Tag("!!map").Content({
                        NB().Kind(yaml::ScalarNode).Value("a").Tag("!!str").Line(1).Column(1),
                        saveNode("x", NB().Kind(yaml::ScalarNode).Value("1").Tag("!!int").Anchor("x").Line(1).Column(4)),
                        NB().Kind(yaml::ScalarNode).Value("b").Tag("!!str").Line(2).Column(1),
                        saveNode("y", NB().Kind(yaml::ScalarNode).Value("2").Tag("!!int").Anchor("y").Line(2).Column(4)),
                        NB().Kind(yaml::ScalarNode).Value("c").Tag("!!str").Line(3).Column(1),
                        NB().Kind(yaml::AliasNode).Value("x").Alias(dropNode("x")).Line(3).Column(4),
                        NB().Kind(yaml::ScalarNode).Value("d").Tag("!!str").Line(4).Column(1),
                        NB().Kind(yaml::AliasNode).Value("y").Tag("").Alias(dropNode("y")).Line(4).Column(4),
                    }),
            }),
        },
        {
            "# One\n# Two\ntrue # Three\n# Four\n# Five\n",
            NB().Kind(yaml::DocumentNode).Line(3).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Value("true").Tag("!!bool").Line(3).Column(1).HeadComment("# One\n# Two").LineComment("# Three").FootComment("# Four\n# Five"),
            }),
        },
        {
            "# š\ntrue # š\n",
            NB().Kind(yaml::DocumentNode).Line(2).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Value("true").Tag("!!bool").Line(2).Column(1).HeadComment("# š").LineComment("# š"),
            }),
        },
        {
            "[decode]\n# One\n\n# Two\n\n# Three\ntrue # Four\n# Five\n\n# Six\n\n# Seven\n",
            NB().Kind(yaml::DocumentNode).Line(7).Column(1).HeadComment("# One\n\n# Two").FootComment("# Six\n\n# Seven").Content({
                NB().Kind(yaml::ScalarNode).Value("true").Tag("!!bool").Line(7).Column(1).HeadComment("# Three").LineComment("# Four").FootComment("# Five"),
            }),
        },
        // Write out the pound character if missing from comments.
        {
            "[encode]# One\n# Two\ntrue # Three\n# Four\n# Five\n",
            NB().Kind(yaml::DocumentNode).Line(3).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Value("true").Tag("!!bool").Line(3).Column(1).HeadComment("One\nTwo\n").LineComment("Three\n").FootComment("Four\nFive\n"),
            }),
        },
        {
            "[encode]#   One\n#   Two\ntrue #   Three\n#   Four\n#   Five\n",
            NB().Kind(yaml::DocumentNode).Line(3).Column(1).Content({
                NB().Kind(yaml::ScalarNode).Value("true").Tag("!!bool").Line(3).Column(1).HeadComment("  One\n  Two").LineComment("  Three").FootComment("  Four\n  Five"),
            }),
        },
        {
            "# DH1\n\n# DH2\n\n# H1\n# H2\ntrue # I\n# F1\n# F2\n\n# DF1\n\n# DF2\n",
            NB().Kind(yaml::DocumentNode).Line(7).Column(1).HeadComment("# DH1\n\n# DH2").FootComment("# DF1\n\n# DF2").Content({
                NB().Kind(yaml::ScalarNode).Value("true").Tag("!!bool").Line(7).Column(1).HeadComment("# H1\n# H2").LineComment("# I").FootComment("# F1\n# F2"),
            }),
        },
        {
            "# DH1\n\n# DH2\n\n# HA1\n# HA2\nka: va # IA\n# FA1\n# FA2\n\n# HB1\n# HB2\nkb: vb # IB\n# FB1\n# FB2\n\n# DF1\n\n# DF2\n",
            NB().Kind(yaml::DocumentNode).Line(7).Column(1).HeadComment("# DH1\n\n# DH2").FootComment("# DF1\n\n# DF2").Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(7).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Line(7).Column(1).Tag("!!str").Value("ka").HeadComment("# HA1\n# HA2").FootComment("# FA1\n# FA2"),
                        NB().Kind(yaml::ScalarNode).Line(7).Column(5).Tag("!!str").Value("va").LineComment("# IA"),
                        NB().Kind(yaml::ScalarNode).Line(13).Column(1).Tag("!!str").Value("kb").HeadComment("# HB1\n# HB2").FootComment("# FB1\n# FB2"),
                        NB().Kind(yaml::ScalarNode).Line(13).Column(5).Tag("!!str").Value("vb").LineComment("# IB"),
                    }),
            }),
        },
        {
            "# DH1\n\n# DH2\n\n# HA1\n# HA2\n- la # IA\n# FA1\n# FA2\n\n# HB1\n# HB2\n- lb # IB\n# FB1\n# FB2\n\n# DF1\n\n# DF2\n",
            NB().Kind(yaml::DocumentNode).Line(7).Column(1).HeadComment("# DH1\n\n# DH2").FootComment("# DF1\n\n# DF2").Content({
                NB().Kind(yaml::SequenceNode).Tag("!!seq").Line(7).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(7).Column(3).Value("la").HeadComment("# HA1\n# HA2").LineComment("# IA").FootComment("# FA1\n# FA2"),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(13).Column(3).Value("lb").HeadComment("# HB1\n# HB2").LineComment("# IB").FootComment("# FB1\n# FB2"),
                    }),
            }),
        },
        {
            "# DH1\n\n- la # IA\n# HB1\n- lb\n",
            NB().Kind(yaml::DocumentNode).Line(3).Column(1).HeadComment("# DH1").Content({
                NB().Kind(yaml::SequenceNode).Tag("!!seq").Line(3).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(3).Column(3).Value("la").LineComment("# IA"),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(5).Column(3).Value("lb").HeadComment("# HB1"),
                    }),
            }),
        },
        {
            "- la # IA\n- lb # IB\n- lc # IC\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::SequenceNode).Tag("!!seq").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(1).Column(3).Value("la").LineComment("# IA"),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(2).Column(3).Value("lb").LineComment("# IB"),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(3).Column(3).Value("lc").LineComment("# IC"),
                    }),
            }),
        },
        {
            "# DH1\n\n# HL1\n- - la\n  # HB1\n  - lb\n",
            NB().Kind(yaml::DocumentNode).Line(4).Column(1).HeadComment("# DH1").Content({
                NB().Kind(yaml::SequenceNode).Tag("!!seq").Line(4).Column(1).Content({
                        NB().Kind(yaml::SequenceNode).Tag("!!seq").Line(4).Column(3).HeadComment("# HL1").Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Line(4).Column(5).Value("la"),
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Line(6).Column(5).Value("lb").HeadComment("# HB1"),
                            }),
                    }),
            }),
        },
        {
            "# DH1\n\n# HL1\n- # HA1\n  - la\n  # HB1\n  - lb\n",
            NB().Kind(yaml::DocumentNode).Line(4).Column(1).HeadComment("# DH1").Content({
                NB().Kind(yaml::SequenceNode).Tag("!!seq").Line(4).Column(1).Content({
                        NB().Kind(yaml::SequenceNode).Tag("!!seq").Line(5).Column(3).HeadComment("# HL1").Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Line(5).Column(5).Value("la").HeadComment("# HA1"),
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Line(7).Column(5).Value("lb").HeadComment("# HB1"),
                            }),
                    }),
            }),
        },
        {
            "[decode]# DH1\n\n# HL1\n- # HA1\n\n  - la\n  # HB1\n  - lb\n",
            NB().Kind(yaml::DocumentNode).Line(4).Column(1).HeadComment("# DH1").Content({
                NB().Kind(yaml::SequenceNode).Tag("!!seq").Line(4).Column(1).Content({
                        NB().Kind(yaml::SequenceNode).Tag("!!seq").Line(6).Column(3).HeadComment("# HL1").Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Line(6).Column(5).Value("la").HeadComment("# HA1\n"),
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Line(8).Column(5).Value("lb").HeadComment("# HB1"),
                            }),
                    }),
            }),
        },
        {
            "# DH1\n\n# HA1\nka:\n  # HB1\n  kb:\n    # HC1\n    # HC2\n    - lc # IC\n    # FC1\n    # FC2\n\n    # HD1\n    - ld # ID\n    # FD1\n\n# DF1\n",
            NB().Kind(yaml::DocumentNode).Line(4).Column(1).HeadComment("# DH1").FootComment("# DF1").Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(4).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(4).Column(1).Value("ka").HeadComment("# HA1"),
                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(6).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Line(6).Column(3).Value("kb").HeadComment("# HB1"),
                                NB().Kind(yaml::SequenceNode).Line(9).Column(5).Tag("!!seq").Content({
                                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(9).Column(7).Value("lc").HeadComment("# HC1\n# HC2").LineComment("# IC").FootComment("# FC1\n# FC2"),
                                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(14).Column(7).Value("ld").HeadComment("# HD1").LineComment("# ID").FootComment("# FD1"),
                                    }),
                            }),
                    }),
            }),
        },
        {
            "# DH1\n\n# HA1\nka:\n  # HB1\n  kb:\n    # HC1\n    # HC2\n    - lc # IC\n    # FC1\n    # FC2\n\n    # HD1\n    - ld # ID\n    # FD1\nke: ve\n\n# DF1\n",
            NB().Kind(yaml::DocumentNode).Line(4).Column(1).HeadComment("# DH1").FootComment("# DF1").Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(4).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(4).Column(1).Value("ka").HeadComment("# HA1"),
                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(6).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Line(6).Column(3).Value("kb").HeadComment("# HB1"),
                                NB().Kind(yaml::SequenceNode).Line(9).Column(5).Tag("!!seq").Content({
                                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(9).Column(7).Value("lc").HeadComment("# HC1\n# HC2").LineComment("# IC").FootComment("# FC1\n# FC2"),
                                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(14).Column(7).Value("ld").HeadComment("# HD1").LineComment("# ID").FootComment("# FD1"),
                                    }),
                            }),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(16).Column(1).Value("ke"),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(16).Column(5).Value("ve"),
                    }),
            }),
        },
        {
            "# DH1\n\n# DH2\n\n# HA1\n# HA2\nka:\n  # HB1\n  # HB2\n  kb:\n"
            "    # HC1\n    # HC2\n    kc:\n      # HD1\n      # HD2\n      kd: vd\n      # FD1\n      # FD2\n"
            "    # FC1\n    # FC2\n  # FB1\n  # FB2\n# FA1\n# FA2\n\n# HE1\n# HE2\nke: ve\n# FE1\n# FE2\n\n# DF1\n\n# DF2\n",
            NB().Kind(yaml::DocumentNode).HeadComment("# DH1\n\n# DH2").FootComment("# DF1\n\n# DF2").Line(7).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(7).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ka").HeadComment("# HA1\n# HA2").FootComment("# FA1\n# FA2").Line(7).Column(1),
                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(10).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kb").HeadComment("# HB1\n# HB2").FootComment("# FB1\n# FB2").Line(10).Column(3),
                                NB().Kind(yaml::MappingNode).Tag("!!map").Line(13).Column(5).Content({
                                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kc").HeadComment("# HC1\n# HC2").FootComment("# FC1\n# FC2").Line(13).Column(5),
                                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(16).Column(7).Content({
                                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kd").HeadComment("# HD1\n# HD2").FootComment("# FD1\n# FD2").Line(16).Column(7),
                                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vd").Line(16).Column(11),
                                            }),
                                    }),
                            }),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ke").HeadComment("# HE1\n# HE2").FootComment("# FE1\n# FE2").Line(28).Column(1),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ve").Line(28).Column(5),
                    }),
            }),
        },
        // Same as above but indenting ke in so it's also part of ka's value.
        {
            "# DH1\n\n# DH2\n\n# HA1\n# HA2\nka:\n  # HB1\n  # HB2\n  kb:\n"
            "    # HC1\n    # HC2\n    kc:\n      # HD1\n      # HD2\n      kd: vd\n      # FD1\n      # FD2\n"
            "    # FC1\n    # FC2\n  # FB1\n  # FB2\n\n  # HE1\n  # HE2\n  ke: ve\n  # FE1\n  # FE2\n# FA1\n# FA2\n\n# DF1\n\n# DF2\n",
            NB().Kind(yaml::DocumentNode).HeadComment("# DH1\n\n# DH2").FootComment("# DF1\n\n# DF2").Line(7).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(7).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ka").HeadComment("# HA1\n# HA2").FootComment("# FA1\n# FA2").Line(7).Column(1),
                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(10).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kb").HeadComment("# HB1\n# HB2").FootComment("# FB1\n# FB2").Line(10).Column(3),
                                NB().Kind(yaml::MappingNode).Tag("!!map").Line(13).Column(5).Content({
                                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kc").HeadComment("# HC1\n# HC2").FootComment("# FC1\n# FC2").Line(13).Column(5),
                                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(16).Column(7).Content({
                                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kd").HeadComment("# HD1\n# HD2").FootComment("# FD1\n# FD2").Line(16).Column(7),
                                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vd").Line(16).Column(11),
                                            }),
                                    }),
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ke").HeadComment("# HE1\n# HE2").FootComment("# FE1\n# FE2").Line(26).Column(3),
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ve").Line(26).Column(7),
                            }),
                    }),
            }),
        },
        // Decode only due to lack of newline at the end.
        {
            "[decode]# HA1\nka:\n  # HB1\n  kb: vb\n  # FB1\n# FA1",
            NB().Kind(yaml::DocumentNode).Line(2).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(2).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ka").HeadComment("# HA1").FootComment("# FA1").Line(2).Column(1),
                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(4).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kb").HeadComment("# HB1").FootComment("# FB1").Line(4).Column(3),
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vb").Line(4).Column(7),
                            }),
                    }),
            }),
        },
        // Same as above, but with newline at the end.
        {
            "# HA1\nka:\n  # HB1\n  kb: vb\n  # FB1\n# FA1\n",
            NB().Kind(yaml::DocumentNode).Line(2).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(2).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ka").HeadComment("# HA1").FootComment("# FA1").Line(2).Column(1),
                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(4).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kb").HeadComment("# HB1").FootComment("# FB1").Line(4).Column(3),
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vb").Line(4).Column(7),
                            }),
                    }),
            }),
        },
        // Same as above, but without FB1.
        {
            "# HA1\nka:\n  # HB1\n  kb: vb\n# FA1\n",
            NB().Kind(yaml::DocumentNode).Line(2).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(2).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ka").HeadComment("# HA1").FootComment("# FA1").Line(2).Column(1),
                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(4).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kb").HeadComment("# HB1").Line(4).Column(3),
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vb").Line(4).Column(7),
                            }),
                    }),
            }),
        },
        // Same as above, but with two newlines at the end. Decode-only for that.
        {
            "[decode]# HA1\nka:\n  # HB1\n  kb: vb\n  # FB1\n# FA1\n\n",
            NB().Kind(yaml::DocumentNode).Line(2).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(2).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ka").HeadComment("# HA1").FootComment("# FA1").Line(2).Column(1),
                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(4).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kb").HeadComment("# HB1").FootComment("# FB1").Line(4).Column(3),
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vb").Line(4).Column(7),
                            }),
                    }),
            }),
        },
        // Similar to above, but make HB1 look more like a footer of ka.
        {
            "[decode]# HA1\nka:\n# HB1\n\n  kb: vb\n# FA1\n",
            NB().Kind(yaml::DocumentNode).Line(2).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(2).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ka").HeadComment("# HA1").FootComment("# FA1").Line(2).Column(1),
                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(5).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kb").HeadComment("# HB1\n").Line(5).Column(3),
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vb").Line(5).Column(7),
                            }),
                    }),
            }),
        },
        {
            "ka:\n  kb: vb\n# FA1\n\nkc: vc\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ka").Line(1).Column(1).FootComment("# FA1"),
                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(2).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kb").Line(2).Column(3),
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vb").Line(2).Column(7),
                            }),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kc").Line(5).Column(1),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vc").Line(5).Column(5),
                    }),
            }),
        },
        {
            "ka:\n  kb: vb\n# HC1\nkc: vc\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ka").Line(1).Column(1),
                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(2).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kb").Line(2).Column(3),
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vb").Line(2).Column(7),
                            }),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kc").HeadComment("# HC1").Line(4).Column(1),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vc").Line(4).Column(5),
                    }),
            }),
        },
        // Decode only due to empty line before HC1.
        {
            "[decode]ka:\n  kb: vb\n\n# HC1\nkc: vc\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ka").Line(1).Column(1),
                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(2).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kb").Line(2).Column(3),
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vb").Line(2).Column(7),
                            }),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kc").HeadComment("# HC1").Line(5).Column(1),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vc").Line(5).Column(5),
                    }),
            }),
        },
        // Decode-only due to empty lines around HC1.
        {
            "[decode]ka:\n  kb: vb\n\n# HC1\n\nkc: vc\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ka").Line(1).Column(1),
                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(2).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kb").Line(2).Column(3),
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vb").Line(2).Column(7),
                            }),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kc").HeadComment("# HC1\n").Line(6).Column(1),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vc").Line(6).Column(5),
                    }),
            }),
        },
        {
            "ka: # IA\n  kb: # IB\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ka").Line(1).Column(1).LineComment("# IA"),
                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(2).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kb").Line(2).Column(3).LineComment("# IB"),
                                NB().Kind(yaml::ScalarNode).Tag("!!null").Line(2).Column(6),
                            }),
                    }),
            }),
        },
        {
            "# HA1\nka:\n  # HB1\n  kb: vb\n  # FB1\n# HC1\n# HC2\nkc: vc\n# FC1\n# FC2\n",
            NB().Kind(yaml::DocumentNode).Line(2).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(2).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ka").HeadComment("# HA1").Line(2).Column(1),
                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(4).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kb").HeadComment("# HB1").FootComment("# FB1").Line(4).Column(3),
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vb").Line(4).Column(7),
                            }),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kc").HeadComment("# HC1\n# HC2").FootComment("# FC1\n# FC2").Line(8).Column(1),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vc").Line(8).Column(5),
                    }),
            }),
        },
        // Same as above, but decode only due to empty line between ka's value and kc's headers.
        {
            "[decode]# HA1\nka:\n  # HB1\n  kb: vb\n  # FB1\n\n# HC1\n# HC2\nkc: vc\n# FC1\n# FC2\n",
            NB().Kind(yaml::DocumentNode).Line(2).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(2).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ka").HeadComment("# HA1").Line(2).Column(1),
                        NB().Kind(yaml::MappingNode).Tag("!!map").Line(4).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kb").HeadComment("# HB1").FootComment("# FB1").Line(4).Column(3),
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vb").Line(4).Column(7),
                            }),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kc").HeadComment("# HC1\n# HC2").FootComment("# FC1\n# FC2").Line(9).Column(1),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("vc").Line(9).Column(5),
                    }),
            }),
        },
        {
            "# H1\n[la, lb] # I\n# F1\n",
            NB().Kind(yaml::DocumentNode).Line(2).Column(1).Content({
                NB().Kind(yaml::SequenceNode).Tag("!!seq").Style(yaml::FlowStyle).Line(2).Column(1).HeadComment("# H1").LineComment("# I").FootComment("# F1").Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(2).Column(2).Value("la"),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(2).Column(6).Value("lb"),
                    }),
            }),
        },
        {
            "# DH1\n\n# SH1\n[\n  # HA1\n  la, # IA\n  # FA1\n\n  # HB1\n  lb, # IB\n  # FB1\n]\n# SF1\n\n# DF1\n",
            NB().Kind(yaml::DocumentNode).Line(4).Column(1).HeadComment("# DH1").FootComment("# DF1").Content({
                NB().Kind(yaml::SequenceNode).Tag("!!seq").Style(yaml::FlowStyle).Line(4).Column(1).HeadComment("# SH1").FootComment("# SF1").Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(6).Column(3).Value("la").HeadComment("# HA1").LineComment("# IA").FootComment("# FA1"),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(10).Column(3).Value("lb").HeadComment("# HB1").LineComment("# IB").FootComment("# FB1"),
                    }),
            }),
        },
        // Same as above, but with extra newlines before FB1 and FB2
        {
            "[decode]# DH1\n\n# SH1\n[\n  # HA1\n  la, # IA\n  # FA1\n\n  # HB1\n  lb, # IB\n\n\n  # FB1\n\n# FB2\n]\n# SF1\n\n# DF1\n",
            NB().Kind(yaml::DocumentNode).Line(4).Column(1).HeadComment("# DH1").FootComment("# DF1").Content({
                NB().Kind(yaml::SequenceNode).Tag("!!seq").Style(yaml::FlowStyle).Line(4).Column(1).HeadComment("# SH1").FootComment("# SF1").Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(6).Column(3).Value("la").HeadComment("# HA1").LineComment("# IA").FootComment("# FA1"),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(10).Column(3).Value("lb").HeadComment("# HB1").LineComment("# IB").FootComment("# FB1\n\n# FB2"),
                    }),
            }),
        },
        {
            "# DH1\n\n# SH1\n[\n  # HA1\n  la,\n  # FA1\n\n  # HB1\n  lb,\n  # FB1\n]\n# SF1\n\n# DF1\n",
            NB().Kind(yaml::DocumentNode).Line(4).Column(1).HeadComment("# DH1").FootComment("# DF1").Content({
                NB().Kind(yaml::SequenceNode).Tag("!!seq").Style(yaml::FlowStyle).Line(4).Column(1).HeadComment("# SH1").FootComment("# SF1").Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(6).Column(3).Value("la").HeadComment("# HA1").FootComment("# FA1"),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(10).Column(3).Value("lb").HeadComment("# HB1").FootComment("# FB1"),
                    }),
            }),
        },
        {
            "ka:\n  kb: [\n    # HA1\n    la,\n    # FA1\n\n    # HB1\n    lb,\n    # FB1\n  ]\n",
            NB().Kind(yaml::DocumentNode).Line(1).Column(1).Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Line(1).Column(1).Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("ka").Line(1).Column(1),
                        NB().Kind(yaml::Kind(0x4)).Tag("!!map").Line(2).Column(3).Content({
                                NB().Kind(yaml::ScalarNode).Tag("!!str").Value("kb").Line(2).Column(3),
                                NB().Kind(yaml::SequenceNode).Style(yaml::Style(0x20)).Tag("!!seq").Line(2).Column(7).Content({
                                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("la").HeadComment("# HA1").FootComment("# FA1").Line(4).Column(5),
                                        NB().Kind(yaml::ScalarNode).Tag("!!str").Value("lb").HeadComment("# HB1").FootComment("# FB1").Line(8).Column(5),
                                    }),
                            }),
                    }),
            }),
        },
        {
            "# DH1\n\n# MH1\n{\n  # HA1\n  ka: va, # IA\n  # FA1\n\n  # HB1\n  kb: vb, # IB\n  # FB1\n}\n# MF1\n\n# DF1\n",
            NB().Kind(yaml::DocumentNode).Line(4).Column(1).HeadComment("# DH1").FootComment("# DF1").Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Style(yaml::FlowStyle).Line(4).Column(1).HeadComment("# MH1").FootComment("# MF1").Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(6).Column(3).Value("ka").HeadComment("# HA1").FootComment("# FA1"),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(6).Column(7).Value("va").LineComment("# IA"),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(10).Column(3).Value("kb").HeadComment("# HB1").FootComment("# FB1"),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(10).Column(7).Value("vb").LineComment("# IB"),
                    }),
            }),
        },
        {
            "# DH1\n\n# MH1\n{\n  # HA1\n  ka: va,\n  # FA1\n\n  # HB1\n  kb: vb,\n  # FB1\n}\n# MF1\n\n# DF1\n",
            NB().Kind(yaml::DocumentNode).Line(4).Column(1).HeadComment("# DH1").FootComment("# DF1").Content({
                NB().Kind(yaml::MappingNode).Tag("!!map").Style(yaml::FlowStyle).Line(4).Column(1).HeadComment("# MH1").FootComment("# MF1").Content({
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(6).Column(3).Value("ka").HeadComment("# HA1").FootComment("# FA1"),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(6).Column(7).Value("va"),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(10).Column(3).Value("kb").HeadComment("# HB1").FootComment("# FB1"),
                        NB().Kind(yaml::ScalarNode).Tag("!!str").Line(10).Column(7).Value("vb"),
                    }),
            }),
        },
        {
            "# DH1\n\n# DH2\n\n# HA1\n# HA2\n- &x la # IA\n# FA1\n# FA2\n\n# HB1\n# HB2\n- *x # IB\n# FB1\n# FB2\n\n# DF1\n\n# DF2\n",
            NB().Kind(yaml::DocumentNode).Line(7).Column(1).HeadComment("# DH1\n\n# DH2").FootComment("# DF1\n\n# DF2").Content({
                NB().Kind(yaml::SequenceNode).Tag("!!seq").Line(7).Column(1).Content({
                        saveNode("x", NB().Kind(yaml::ScalarNode).Tag("!!str").Line(7).Column(3).Value("la").HeadComment("# HA1\n# HA2").LineComment("# IA").FootComment("# FA1\n# FA2").Anchor("x")),
                        NB().Kind(yaml::AliasNode).Line(13).Column(3).Value("x").Alias(dropNode("x")).HeadComment("# HB1\n# HB2").LineComment("# IB").FootComment("# FB1\n# FB2"),
                    }),
            }),
        },
    };
}

}  // namespace

TEST(GoYaml, NodeRoundtrip) {
    auto tests = nodeTests();
    for (std::size_t i = 0; i < tests.size(); i++) {
        const auto& item = tests[i];
        SCOPED_TRACE(std::format("test {}: {}", i, strconv::Quote(item.yaml).view()));
        std::string trace;
        if (item.yaml.find('#') != std::string::npos) {
            trace = "  expected comments:\n";
            fprintComments(trace, item.node.get(), "    ");
        }

        bool decode = true;
        bool encode = true;

        std::string testYaml = item.yaml;
        if (testYaml.starts_with("[decode]")) {
            encode = false;
            testYaml = testYaml.substr(8);
        }
        if (testYaml.starts_with("[encode]")) {
            decode = false;
            testYaml = testYaml.substr(8);
        }

        if (decode) {
            yaml::Node node;
            error err = yaml::Unmarshal(testYaml, &node);
            ASSERT_FALSE(err) << "Unmarshal got error: " << err;
            if (item.yaml.find('#') != std::string::npos) {
                trace += "  obtained comments:\n";
                fprintComments(trace, &node, "    ");
            }
            std::string d = nodeDiff(&node, item.node.get());
            ASSERT_EQ(d, "") << "Nodes are not deep equal.\n" << trace;
        }
        if (encode) {
            ptr<yaml::Node> node = deepCopyNode(item.node);
            bytes::Buffer buf;
            auto enc = yaml::NewEncoder(buf);
            enc.SetIndent(2);
            error err = enc.Encode(node);
            ASSERT_FALSE(err) << "Encode got error: " << err;
            err = enc.Close();
            ASSERT_FALSE(err) << "Close got error: " << err;
            ASSERT_EQ(buf.String().view(), testYaml) << "Encoded YAML mismatch.";

            // Ensure there were no mutations to the tree.
            ASSERT_EQ(nodeDiff(node.get(), item.node.get()), "") << "Node mutated.";
        }
    }
}

namespace {

struct setStringTest {
    std::string str;
    std::string yaml;
    ptr<yaml::Node> node;
};

std::vector<setStringTest> setStringTests() {
    return {
        {
            "something simple",
            "something simple\n",
            NB().Kind(yaml::ScalarNode).Value("something simple").Tag("!!str"),
        },
        {
            R"("quoted value")",
            "'\"quoted value\"'\n",
            NB().Kind(yaml::ScalarNode).Value(R"("quoted value")").Tag("!!str"),
        },
        {
            "multi\nline",
            "|-\n  multi\n  line\n",
            NB().Kind(yaml::ScalarNode).Value("multi\nline").Tag("!!str").Style(yaml::LiteralStyle),
        },
        {
            "123",
            "\"123\"\n",
            NB().Kind(yaml::ScalarNode).Value("123").Tag("!!str"),
        },
        {
            "multi\nline\n",
            "|\n  multi\n  line\n",
            NB().Kind(yaml::ScalarNode).Value("multi\nline\n").Tag("!!str").Style(yaml::LiteralStyle),
        },
        {
            "\200\201\202",
            "!!binary gIGC\n",
            NB().Kind(yaml::ScalarNode).Value("gIGC").Tag("!!binary"),
        },
    };
}

}  // namespace

TEST(GoYaml, SetString) {
    auto tests = setStringTests();
    for (std::size_t i = 0; i < tests.size(); i++) {
        const auto& item = tests[i];
        SCOPED_TRACE(std::format("test {}: {}", i, strconv::Quote(item.str).view()));

        yaml::Node node;
        node.SetString(item.str);
        ASSERT_EQ(nodeDiff(&node, item.node.get()), "") << "Nodes are not deep equal.";

        bytes::Buffer buf;
        auto enc = yaml::NewEncoder(buf);
        enc.SetIndent(2);
        error err = enc.Encode(item.node);
        ASSERT_FALSE(err) << "Encode got error: " << err;
        err = enc.Close();
        ASSERT_FALSE(err) << "Close got error: " << err;
        ASSERT_EQ(buf.String().view(), item.yaml) << "Encoded YAML mismatch.";

        yaml::Node doc;
        err = yaml::Unmarshal(item.yaml, &doc);
        ASSERT_FALSE(err) << "Unmarshal got error: " << err;

        string str;
        err = node.Decode(&str);
        ASSERT_FALSE(err) << "Decode got error: " << err;
        ASSERT_EQ(str.view(), item.str) << "Decoded string mismatch.";
    }
}

namespace {

struct nodeEncodeDecodeTest {
    yaml::Value value;
    std::string yaml;
    ptr<yaml::Node> node;
};

std::vector<nodeEncodeDecodeTest> nodeEncodeDecodeTests() {
    return {
        {
            "something simple",
            "something simple\n",
            NB().Kind(yaml::ScalarNode).Value("something simple").Tag("!!str"),
        },
        {
            R"("quoted value")",
            "'\"quoted value\"'\n",
            NB().Kind(yaml::ScalarNode).Style(yaml::SingleQuotedStyle).Value(R"("quoted value")").Tag("!!str"),
        },
        {
            123,
            "123",
            NB().Kind(yaml::ScalarNode).Value("123").Tag("!!int"),
        },
        {
            yaml::Value::Sequence{1, 2},
            "[1, 2]",
            NB().Kind(yaml::SequenceNode).Tag("!!seq").Content({
                NB().Kind(yaml::ScalarNode).Value("1").Tag("!!int"),
                NB().Kind(yaml::ScalarNode).Value("2").Tag("!!int"),
            }),
        },
        {
            yaml::Value::Mapping{{"a", "b"}},
            "a: b",
            NB().Kind(yaml::MappingNode).Tag("!!map").Content({
                NB().Kind(yaml::ScalarNode).Value("a").Tag("!!str"),
                NB().Kind(yaml::ScalarNode).Value("b").Tag("!!str"),
            }),
        },
    };
}

}  // namespace

TEST(GoYaml, NodeEncodeDecode) {
    auto tests = nodeEncodeDecodeTests();
    for (std::size_t i = 0; i < tests.size(); i++) {
        const auto& item = tests[i];
        SCOPED_TRACE(std::format("Encode/Decode test value #{}: {}", i, item.value.String().view()));

        yaml::Value v;
        error err = item.node->Decode(&v);
        ASSERT_FALSE(err) << "Decode got error: " << err;
        ASSERT_TRUE(v == item.value) << "Decoded value mismatch.\nGot: " << v.String() << "\nWant: " << item.value.String();

        yaml::Node n;
        err = n.Encode(item.value);
        ASSERT_FALSE(err) << "Encode got error: " << err;
        ASSERT_EQ(nodeDiff(&n, item.node.get()), "") << "Encoded node mismatch.";
    }
}

namespace {
struct emptyStruct {};
}  // namespace

TEST(GoYaml, NodeZeroEncodeDecode) {
    // Zero node value behaves as nil when encoding...
    yaml::Node n;
    auto [data, err] = yaml::Marshal(n);
    ASSERT_FALSE(err) << "Marshal got error: " << err;
    ASSERT_EQ(asStringView(data), "null\n");

    // ... and decoding.
    auto v = std::make_shared<emptyStruct>();
    err = n.Decode(&v);
    ASSERT_FALSE(err) << "Decode got error: " << err;
    ASSERT_EQ(v, nullptr) << "Decoded value mismatch.";

    // ... and even when looking for its tag.
    ASSERT_EQ(n.ShortTag().view(), "!!null");

    // Kind zero is still unknown, though.
    n.Line = 1;
    std::tie(std::ignore, err) = yaml::Marshal(n);
    ASSERT_TRUE(err);
    EXPECT_NE(err.Error().find("yaml: cannot encode node with unknown kind 0"), string::npos) << err;
    err = n.Decode(&v);
    ASSERT_TRUE(err);
    EXPECT_NE(err.Error().find("yaml: cannot decode node with unknown kind 0"), string::npos) << err;
}

namespace {
struct omitEmptyNode {
    int64 A = 0;
    [[=yaml::tag(",omitempty")]] yaml::Node B;
};
}  // namespace

TEST(GoYaml, NodeOmitEmpty) {
    omitEmptyNode v;
    v.A = 1;
    auto [data, err] = yaml::Marshal(v);
    ASSERT_FALSE(err) << "Decoded value mismatch. Got: " << err << " Want: nil";
    ASSERT_EQ(asStringView(data), "a: 1\n");

    v.B.Line = 1;
    std::tie(std::ignore, err) = yaml::Marshal(v);
    ASSERT_TRUE(err);
    EXPECT_NE(err.Error().find("yaml: cannot encode node with unknown kind 0"), string::npos) << err;
}
