/* A helper of another version, for the library's mismatch check (helper_attach_test): it answers as a helper does
   when the library's protocol version isn't its own. */
#include "../../src/common/helper_codes.hpp"

int main() {
    return static_cast<int>(wk::common::kHelperProtocolMismatch);
}
