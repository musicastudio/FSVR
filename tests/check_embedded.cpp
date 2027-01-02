// check_embedded: the skin as it is compiled into the plug-in. A description under art/ has no PNG behind it there
// (hollow/cmake/HollowEmbed.cmake leaves it out), so one that doesn't draw, or an image that is in the table neither as a
// PNG nor as a description, would leave a hole in the window. Loads the skin from the table at each of its scales, draws
// every description, and exits non-zero with what the runtime says. (ctest runs it as "plugin-skin")
// check_embedded <skin folder>: whether every file of the folder comes out of the table byte for byte, and only the PNGs of
// drawn images are missing from it. ("plugin-skin-files")
#include <hollow/hollow.h>
#include "core/core.h"
#include "core/paint.h"
#include "embedded_skin.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace hollow;

static int compareFiles(const std::filesystem::path& folder) {
    namespace fs = std::filesystem;
    int faults = 0, packed = 0;
    auto fault = [&](const std::string& path, const char* what) { std::printf("%s %s\n", path.c_str(), what), ++faults; };
    std::map<std::string, const EmbeddedFile*> table;
    for (size_t i = 0; i < kSkinFileCount; ++i)
        if (!table.emplace(kSkinFiles[i].path, &kSkinFiles[i]).second) fault(kSkinFiles[i].path, "is in the table twice");
    size_t found = 0;
    for (const auto& e : fs::recursive_directory_iterator(folder)) {
        const std::string path = fs::relative(e.path(), folder).generic_string(), name = e.path().filename().string();
        if (!e.is_regular_file() || name[0] == '.' || name == "Thumbs.db" || name == "desktop.ini") continue;
        const auto at = table.find(path);
        if (at == table.end()) {
            std::string image = path.compare(0, 7, "scales/") == 0 ? path.substr(std::min(path.find('/', 7), path.size() - 1) + 1) : path.compare(0, 7, "images/") == 0 ? path.substr(7) : "";
            const bool png = image.size() > 4 && image.compare(image.size() - 4, 4, ".png") == 0;
            if (!png || !table.count("art/" + image.substr(0, image.size() - 4) + ".json")) fault(path, "is not embedded");
            continue;
        }
        ++found;
        std::stringstream own;
        own << std::ifstream(e.path(), std::ios::binary).rdbuf();
        const EmbeddedFile& f = *at->second;
        std::string out;
        if (!embeddedFile(f, out)) fault(path, "doesn't unpack");
        else if (out != own.str()) fault(path, "is not the folder's");
        if (!f.unpacked) continue;
        ++packed;
        std::string spoiled((const char*)f.data, f.size);   // the comparison has to notice one bit, and a size that is wrong
        spoiled[f.size / 2] ^= 1;
        if (embeddedFile({f.path, (const unsigned char*)spoiled.data(), f.size, f.unpacked}, out) && out == own.str()) fault(path, "comes out the same with a bit spoiled");
        if (embeddedFile({f.path, f.data, f.size, f.unpacked + 1}, out)) fault(path, "unpacks to a size that isn't its own");
    }
    if (found != table.size()) fault(std::to_string(table.size() - found) + " embedded files", "are not in the folder");
    std::printf("check_embedded: %d of %d embedded files found in the folder, %d packed, %d faults\n", (int)found, (int)table.size(), packed, faults);
    return faults || !packed;
}

int main(int argc, char** argv) {
    if (argc > 1) return compareFiles(argv[1]);
    if (const char* dir = std::getenv("HOLLOW_SKIN_DIR"); dir && *dir) return std::puts("check_embedded: HOLLOW_SKIN_DIR is set, so this would not be the embedded skin"), 1;
    std::map<std::string, std::string> faults;   // what is said, and at which scales
    auto fault = [&](const std::string& what, const std::string& where) { faults[what] += " " + where; };

    const auto skin = loadSkin();
    if (!skin->files || skin->views.empty()) return std::puts("check_embedded: the embedded skin doesn't load"), 1;
    const auto& files = *skin->files;
    const std::vector<double> scales = skin->scales.empty() ? std::vector<double>{1} : skin->scales;

    // Every image a view or skin.json shows is loaded with the skin.
    for (double s : scales) {
        std::string said, line;
        scaledSkin(*skin, s, &said);
        for (std::istringstream lines(said); std::getline(lines, line);) fault(line, formatNumber("%gx", s));
    }
    Json meta;
    if (parseJson(files.at("skin.json"), meta))
        for (const auto& m : meta["images"].members)
            if (!files.count("images/" + m.first + ".png") && !files.count("art/" + m.first + ".json")) fault("missing image " + m.first, "in skin.json's \"images\"");

    // Every description, whether a view shows it or not.
    int drawn = 0;
    for (size_t i = 0; i < kSkinFileCount; ++i) {
        const std::string path = kSkinFiles[i].path;
        if (path.compare(0, 4, "art/") != 0 || path.compare(0, 10, "art/parts/") == 0 || path == "art/materials.json" || path == "art/lights.json") continue;
        if (path.size() < 10 || path.compare(path.size() - 5, 5, ".json") != 0) continue;
        const std::string name = path.substr(4, path.size() - 9);
        ++drawn;
        if (files.count("images/" + name + ".png")) fault("images/" + name + ".png is embedded beside its description", "");
        for (double s : scales) {
            Image img;
            paint::Shared shared;
            shared.palette = skin->colours;
            std::string said;
            if (!paint::draw(files, name, s, img, &shared, &said)) fault(said.empty() ? path + ": doesn't draw" : said, formatNumber("%gx", s));
        }
    }
    for (const auto& [what, where] : faults) std::printf("%s (%s)\n", what.c_str(), where.empty() ? "" : where.c_str() + 1);
    std::printf("check_embedded: %s, %d files, %d drawn images at %d scales, %d faults\n", pluginInfo().name, (int)kSkinFileCount, drawn, (int)scales.size(), (int)faults.size());
    return faults.empty() ? 0 : 1;
}
