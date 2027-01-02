// hollow-render <skin_dir> <view> <out.png> [state file] [--scale s]: renders one view of a skin folder, as
// the runtime draws it with every value at its default (or the state's), at 1x or one of the skin's scales.
// hollow-render <skin_dir> --element <name> <out.png> [--scale s]: draws one element (art/<name>.json) with all its
// tiles, without a view, at any scale.
#include "core/core.h"
#include "core/paint.h"
#include "embedded_skin.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <iterator>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#define STBIW_WINDOWS_UTF8
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include "stb/stb_image_write.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace hollow {
// The tool reads a folder; it has no embedded skin.
const EmbeddedFile kSkinFiles[] = {{"", nullptr, 0}};
const size_t kSkinFileCount = 0;
// No product either: the Linux window code names the standalone's window by it, which a tool never opens.
const Info& pluginInfo() { static const Info i{"", "", "", "", "", ""}; return i; }
}

int main(int argc, char** argv) {
    double scale = 0;
    if (argc >= 6 && std::string(argv[argc - 2]) == "--scale") {
        scale = std::atof(argv[argc - 1]);
        argc -= 2;
    }
    const bool element = argc == 5 && std::string(argv[2]) == "--element";
    if (argc != 4 && argc != 5) {
        std::fprintf(stderr, "usage: hollow-render <skin_dir> <view> <out.png> [state file] [--scale s]\n"
                             "       hollow-render <skin_dir> --element <name> <out.png> [--scale s]\n");
        return 2;
    }
    std::string err;
    auto skin = hollow::loadSkinDir(argv[1], &err);
    if (!err.empty()) std::fprintf(stderr, "%s", err.c_str());
    if (!skin) return 1;
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    std::string state;
    if (element) {
        hollow::Image img;
        hollow::paint::Shared shared;
        shared.palette = skin->colours;
        std::string wrong;
        if (!hollow::paint::draw(*skin->files, argv[3], scale > 0 ? scale : 1, img, &shared, &wrong)) {
            std::fprintf(stderr, "%s\n", wrong.empty() ? ("no art/" + std::string(argv[3]) + ".json in " + argv[1]).c_str() : wrong.c_str());
            return 1;
        }
        w = img.w, h = img.h;
        for (uint32_t p : img.px) rgba.insert(rgba.end(), {(uint8_t)(p >> 16), (uint8_t)(p >> 8), (uint8_t)p, (uint8_t)(p >> 24)});
    } else if (argc == 5) {   // a saved state (params, text data) to render with
        std::ifstream f(argv[4], std::ios::binary);
        state.assign(std::istreambuf_iterator<char>(f), {});
    }
    if (!element && !hollow::renderView(*skin, argv[2], rgba, w, h, state, scale)) {
        std::fprintf(stderr, "no view '%s' in %s\n", argv[2], argv[1]);
        return 1;
    }
    const char* out = argv[element ? 4 : 3];
    if (!stbi_write_png(out, w, h, 4, rgba.data(), w * 4)) {
        std::fprintf(stderr, "cannot write %s\n", out);
        return 1;
    }
    return 0;
}
