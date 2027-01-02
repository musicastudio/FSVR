// The skin folder compiled into the plug-in. framework/cmake/HollowEmbed.cmake generates the
// definitions (one array per file) for each product; the core reads them in loadSkin().
#pragma once
#include <cstddef>
#include <string>

namespace hollow {
struct EmbeddedFile {
    const char* path;            // relative to the skin folder, '/' separated: "views/main.json"
    const unsigned char* data;
    size_t size;
    size_t unpacked = 0;         // where data is packed (raw deflate), the file's own size; 0: data is the file
};
extern const EmbeddedFile kSkinFiles[];
extern const size_t kSkinFileCount;
// The file as it was in the folder, into `out`; false when it is packed and doesn't come out at its size.
bool embeddedFile(const EmbeddedFile&, std::string& out);
} // namespace hollow
