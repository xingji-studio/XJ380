// Host-side fake VFS; the registry serialization and permission code under
// test are the production kernel/ime_config.cpp, not a reimplementation.
#include "ime_internal.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fs/vfs/vfs.h>
#include <map>
#include <string>
#include <vector>

static thread_control_block              task    = {TASK_APPLICATION_LEVEL, 0, 0};
static vfs_node                          root    = {};
vfs_node_t                               rootdir = &root;
static std::map<std::string, vfs_node *> nodes;
static std::map<vfs_node *, std::string> contents;
static bool                              fail_config_write;
static bool                              fail_store_write;

tcb_t get_current_task()
{
    return &task;
}
char *normalize_path(const char *path)
{
    if (!path) return nullptr;
    std::vector<std::string> parts;
    const char              *begin = path;
    for (const char *p = path;; ++p)
    {
        if (*p != '/' && *p) continue;
        std::string part(begin, p);
        if (part == "..")
        {
            if (!parts.empty()) parts.pop_back();
        }
        else if (!part.empty() && part != ".")
            parts.push_back(part);
        begin = p + 1;
        if (!*p) break;
    }
    std::string full;
    for (auto &part : parts)
        full += "/" + part;
    return strdup(full.empty() ? "/" : full.c_str());
}
vfs_node_t vfs_open(const char *path)
{
    char       *p = normalize_path(path);
    std::string key(p);
    free(p);
    if (key == "/") return rootdir;
    auto found = nodes.find(key);
    if (found == nodes.end()) return nullptr;
    vfs_node_t node = found->second;
    return ime_vfs_access(node, nullptr, IME_FILE_READ) ? node : nullptr;
}
int vfs_close(vfs_node_t)
{
    return 0;
}
int vfs_mkfile(const char *path)
{
    if (!ime_vfs_access(nullptr, path, IME_FILE_WRITE)) return -1;
    auto        node = new vfs_node{};
    std::string key(path);
    size_t      slash = key.rfind('/');
    node->name        = strdup(key.substr(slash + 1).c_str());
    node->parent      = slash ? nodes[key.substr(0, slash)] : rootdir;
    nodes[key]        = node;
    contents[node]    = "";
    return 0;
}
int vfs_resize(vfs_node_t node, size_t size)
{
    if (!ime_vfs_access(node, nullptr, IME_FILE_WRITE)) return -1;
    contents[node].resize(size);
    node->size = size;
    return 0;
}
size_t vfs_read(vfs_node_t node, void *data, size_t offset, size_t size)
{
    if (!ime_vfs_access(node, nullptr, IME_FILE_READ)) return (size_t)-1;
    auto &text = contents[node];
    if (offset > text.size()) return 0;
    size = std::min(size, text.size() - offset);
    memcpy(data, text.data() + offset, size);
    return size;
}
size_t vfs_write(vfs_node_t node, void *data, size_t offset, size_t size)
{
    if (!ime_vfs_access(node, nullptr, IME_FILE_WRITE)) return (size_t)-1;
    if (fail_config_write && !strcmp(node->name, "settings.json")) return 0;
    if (fail_store_write && node->name[0] == 'u') return 0;
    auto &text = contents[node];
    if (text.size() < offset + size) text.resize(offset + size);
    memcpy(text.data() + offset, data, size);
    node->size = text.size();
    return size;
}
int vfs_delete(vfs_node_t node)
{
    if (!ime_vfs_access(node, nullptr, IME_FILE_REMOVE)) return -1;
    for (auto it = nodes.begin(); it != nodes.end(); ++it)
    {
        if (it->second == node)
        {
            nodes.erase(it);
            break;
        }
    }
    contents.erase(node);
    free(node->name);
    delete node;
    return 0;
}
static void seed(const char *path, const char *text)
{
    task.ime_config_depth++;
    vfs_node_t node = vfs_open(path);
    if (!node)
    {
        assert(vfs_mkfile(path) == 0);
        node = vfs_open(path);
    }
    contents[node] = text;
    node->size     = strlen(text);
    task.ime_config_depth--;
}
static std::string disk(const char *path)
{
    return contents[nodes.at(path)];
}

int main()
{
    root.type = file_dir;
    assert(!ime_vfs_access(nullptr, "/settings.json", IME_FILE_READ));
    assert(!ime_vfs_access(nullptr, "/tmp/../SETTINGS.JSON", IME_FILE_WRITE));
    assert(!ime_vfs_access(nullptr, "/settings.json.ime-new", IME_FILE_READ));
    assert(!ime_vfs_access(nullptr, "/settings.json.ime-backup", IME_FILE_WRITE));
    vfs_node raw = {};
    raw.type     = file_block;
    assert(!ime_vfs_access(&raw, nullptr, IME_FILE_READ));
    task.ime_storage_depth++;
    assert(ime_vfs_access(&raw, nullptr, IME_FILE_READ));
    task.ime_storage_depth--;
    assert(!ime_vfs_access(nullptr, nullptr, IME_FILE_MOUNT));
    assert(!ime_vfs_access(nullptr, "/apps", IME_FILE_WRITE));
    assert(!ime_vfs_access(nullptr, "/apps/system", IME_FILE_WRITE));
    assert(!ime_vfs_access(nullptr, "/apps/system/ctrlmenu.elf", IME_FILE_WRITE));
    assert(ime_vfs_access(nullptr, "/apps/system/ctrlmenu.elf", IME_FILE_READ));
    assert(!ime_vfs_access(nullptr, "/apps/xingji-pinyin/settings.elf", IME_FILE_WRITE));
    assert(!ime_vfs_access(nullptr, "/apps/xingji-pinyin/inmeth_pinyin.elf", IME_FILE_REMOVE));
    assert(ime_vfs_access(nullptr, "/apps/xingji-pinyin/settings.elf", IME_FILE_READ));
    assert(!ime_vfs_access(nullptr, "/apps/xingji-pinyin", IME_FILE_WRITE));
    assert(!ime_vfs_access(nullptr, "/config", IME_FILE_WRITE));
    assert(!ime_vfs_access(nullptr, "/CONFIG/XINGJI-PINYIN/new", IME_FILE_READ));
    assert(ime_vfs_access(nullptr, "/config/README.md", IME_FILE_READ));
    vfs_node apps = {}, pinyin_alias = {}, settings_file = {};
    apps.name = (char *)"apps"; apps.parent = rootdir;
    pinyin_alias.name = (char *)"XINGJI~1"; pinyin_alias.parent = &apps;
    ime_vfs_resolved_name(&pinyin_alias, "xingji-pinyin");
    settings_file.name = (char *)"SETTIN~1.ELF"; settings_file.parent = &pinyin_alias;
    assert(ime_vfs_access(&settings_file, nullptr, IME_FILE_READ));
    assert(!ime_vfs_access(&settings_file, nullptr, IME_FILE_WRITE));
    vfs_node short_alias = {};
    short_alias.parent   = rootdir;
    short_alias.name     = strdup("SETTIN~1.JSO");
    ime_vfs_resolved_name(&short_alias, "settings.json");
    assert(!ime_vfs_access(&short_alias, nullptr, IME_FILE_READ));
    vfs_node proxy = {};
    proxy.linkto   = &short_alias;
    assert(!ime_vfs_access(&proxy, nullptr, IME_FILE_WRITE));
    free(short_alias.name);
    assert(ime_vfs_access(nullptr, "/users/alice/settings.json", IME_FILE_WRITE));
    assert(ime_valid_id("vendor.pinyin") && !ime_valid_id("../pinyin"));
    seed("/settings.json", "{\"keep\":{\"number\":9007199254740993,\"array\":[true,null,\"x,y\\\"z\"]}}");
    ImeRegistry registry = {};
    assert(ime_config_load(&registry) == 0 && !registry.provisioned);
    registry.count       = 1;
    registry.mode        = 1;
    registry.provisioned = true;
    strcpy(registry.active, "vendor.pinyin");
    strcpy(registry.entries[0].id, "vendor.pinyin");
    strcpy(registry.entries[0].name, "拼音\"测试");
    strcpy(registry.entries[0].executable, "/apps/pinyin.elf");
    assert(ime_config_save(&registry) == 0);
    assert(disk("/settings.json").find("9007199254740993") != std::string::npos);
    assert(disk("/settings.json").find("x,y\\\"z") != std::string::npos);
    assert(!vfs_open("/settings.json")); // Registration grants no subsequent access.
    ImeRegistry loaded = {};
    assert(ime_config_load(&loaded) == 0 && loaded.count == 1 && loaded.provisioned);
    assert(!strcmp(loaded.entries[0].name, registry.entries[0].name));
    assert(task.ime_config_depth == 0);
    std::string committed = disk("/settings.json");
    // Simulate power loss between journal verification and root replacement.
    seed("/settings.json.ime-new", committed.c_str());
    seed("/settings.json", "{broken");
    assert(ime_config_load(&loaded) == 0 && disk("/settings.json") == committed);
    assert(nodes.count("/settings.json.ime-new") == 0);
    fail_config_write = true;
    loaded.mode       = 0;
    assert(ime_config_save(&loaded) < 0);
    assert(nodes.count("/settings.json.ime-new") == 0);
    fail_config_write = false;
    seed("/settings.json", "{broken");
    assert(ime_config_load(&loaded) == 0); // Recover last verified backup.
    seed("/settings.json", "{\"input_method\":{\"version\":2,\"installed\":[]}}");
    task.ime_config_depth++;
    vfs_delete(vfs_open("/settings.json.ime-backup"));
    task.ime_config_depth--;
    assert(ime_config_load(&loaded) < 0); // Never silently overwrite unknown format.
    puts("Settings policy, preservation, journal and recovery tests passed");
}
