#include <gopp/fmt.hpp>
#include <gopp/protoimpl.hpp>

namespace gopp::protoimpl {

error parseError(int n) { return fmt::Errorf("{}: {}", fmt::W(proto::Error), fmt::W(protowire::ParseError(n))); }

error errorf(std::string_view what) { return fmt::Errorf("{}: {}", fmt::W(proto::Error), what); }

}  // namespace gopp::protoimpl
