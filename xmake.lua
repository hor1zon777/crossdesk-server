set_project("crossdesk_server")

add_rules("mode.release", "mode.debug")
set_languages("c++17")

add_rules("mode.release", "mode.debug")

add_requires("asio 1.32.0", "nlohmann_json 3.11.3", "spdlog 1.14.1", "sqlite3 3.49.0", "websocketpp 0.8.2")
add_requires("openssl3 3.3.2", {system = false})

add_defines("ASIO_STANDALONE", "ASIO_HAS_STD_TYPE_TRAITS",
    "ASIO_HAS_STD_SHARED_PTR", "ASIO_HAS_STD_ADDRESSOF", "ASIO_HAS_STD_ATOMIC",
    "ASIO_HAS_STD_CHRONO", "ASIO_HAS_CSTDINT", "ASIO_HAS_STD_ARRAY",
    "ASIO_HAS_STD_SYSTEM_ERROR", "SIGNAL_LOGGER")

if is_os("windows") then
    add_defines("_WEBSOCKETPP_CPP11_INTERNAL_")
    add_links("ws2_32", "Bcrypt")
elseif is_os("linux") then 
    add_links("pthread")
    set_config("cxxflags", "-fPIC")
end

add_packages("spdlog", "websocketpp", "openssl3", "sqlite3", "asio", "nlohmann_json")

includes("thirdparty")

-- 服务端版本号：tag 构建取 tag 名，否则取 git describe。
rule("crossdesk.version")
    on_load(function (target)
        local version = os.getenv("GITHUB_REF_TYPE") == "tag" and os.getenv("GITHUB_REF_NAME")
        if not version or version == "" then
            local output = try {function ()
                return os.iorunv("git",
                    {"describe", "--tags", "--match", "v[0-9]*", "--always", "--dirty"},
                    {curdir = os.projectdir()})
            end}
            version = output and output:trim() or "dev"
        end
        target:add("defines", 'CROSSDESK_SERVER_VERSION="' .. version:gsub("[^%w%.%+%-%_]", "_") .. '"')
    end)

-- 将管理后台静态资源内嵌进二进制，部署时只需一个可执行文件。
-- 自行生成而不用 utils.bin2c，避免不同 xmake 版本的结尾 0 字节差异。
rule("crossdesk.embed_admin_web")
    on_load(function (target)
        local webdir = path.join(os.projectdir(), "src", "admin", "web")
        local names = {"index.html", "admin.css", "admin.js", "crossdesk-logo.png"}
        local lines = {
            "// 由 xmake.lua 自动生成，请勿手动修改。",
            "#include \"admin_web_assets.h\"",
            "",
            "namespace {"
        }
        for index, name in ipairs(names) do
            local data = io.readfile(path.join(webdir, name), {encoding = "binary"})
            assert(data, "missing admin web asset: " .. name)
            table.insert(lines, "const unsigned char kAsset" .. index .. "[] = {")
            local chunk = {}
            for offset = 1, #data do
                table.insert(chunk, string.format("0x%02x,", data:byte(offset)))
                if #chunk == 24 then
                    table.insert(lines, table.concat(chunk))
                    chunk = {}
                end
            end
            if #chunk > 0 then
                table.insert(lines, table.concat(chunk))
            end
            table.insert(lines, "0x00};")
        end
        table.insert(lines, "}  // namespace")
        table.insert(lines, "")
        table.insert(lines, "const EmbeddedAdminWebAsset kEmbeddedAdminWebAssets[] = {")
        for index, name in ipairs(names) do
            -- 末尾补的 0x00 不计入资源大小。
            table.insert(lines, string.format("    {\"%s\", kAsset%d, sizeof(kAsset%d) - 1},", name, index, index))
        end
        table.insert(lines, "};")
        table.insert(lines, "const size_t kEmbeddedAdminWebAssetCount = sizeof(kEmbeddedAdminWebAssets) / sizeof(kEmbeddedAdminWebAssets[0]);")
        table.insert(lines, "")
        local content = table.concat(lines, "\n")
        local outfile = path.join(target:autogendir(), "admin_web_assets.cpp")
        -- 内容不变时不重写，避免无谓的重新编译。
        if not os.isfile(outfile) or io.readfile(outfile) ~= content then
            io.writefile(outfile, content)
        end
        target:add("files", outfile)
    end)

target("log")
    set_kind("object")
    add_files("src/log/log.cpp")
    add_includedirs("src/log", {public = true})

target("common")
    set_kind("headeronly")
    add_includedirs("src/common", {public = true})

target("device_db_manager")
    set_kind("object")
    add_deps("log", "common")
    add_files("src/device_db_manager/*.cpp")
    add_includedirs("src/device_db_manager", {public = true})

target("transmission")
    set_kind("object")
    add_deps("log", "common")
    add_files("src/transmission_manager.cpp")
    add_includedirs("src", {public = true})

target("notification")
    set_kind("object")
    add_files("src/notification/*.cpp")
    add_includedirs("src/notification", {public = true})

target("admin")
    set_kind("object")
    add_deps("log", "transmission", "presence", "device_db_manager", "notification")
    add_files("src/admin/*.cpp")
    add_includedirs("src/admin", "src", "src/device_db_manager", "src/log", {public = true})
    add_rules("crossdesk.version", "crossdesk.embed_admin_web")

target("bootstrap")
    set_kind("object")
    add_files("src/bootstrap/*.cpp")
    add_includedirs("src", {public = true})

target("negotiation")
    set_kind("object")
    add_deps("log", "transmission", "device_db_manager")
    add_files("src/signal_negotiation.cpp", "src/device_login.cpp", "src/account_service.cpp", "src/device_auth_limiter.cpp", "src/turn_credentials.cpp", "src/ice_server_config_issuer.cpp", "src/session_recovery.cpp")
    add_includedirs("src", {public = true})

target("presence")
    set_kind("object")
    add_deps("log", "common", "negotiation")
    add_files("src/presence_manager.cpp")

target("server")
    set_kind("object")
    add_deps("log", "common", "negotiation", "presence", "admin", "notification")
    add_files("src/signal_server.cpp", "src/resource_monitor.cpp", "src/trusted_proxies.cpp")

target("crossdesk_server")
    set_kind("binary")
    add_rules("crossdesk.version")
    add_deps("log", "common", "server", "bootstrap")
    add_files("src/main.cpp")
    if is_os("linux") then
        -- 静态链接 C++ 运行库，发布的二进制只依赖 glibc，可直接拷贝运行。
        add_ldflags("-static-libstdc++", "-static-libgcc", {force = true})
    end

target("bootstrap_test")
    set_kind("binary")
    set_default(false)
    add_deps("bootstrap")
    add_files("tests/bootstrap_test.cpp")
    add_includedirs("src")

target("presence_manager_test")
    set_kind("binary")
    set_default(false)
    add_deps("presence")
    add_files("tests/presence_manager_test.cpp")
    add_includedirs("src", "src/device_db_manager", "src/log")

target("device_retention_test")
    set_kind("binary")
    set_default(false)
    add_deps("device_db_manager")
    add_files("tests/device_retention_test.cpp")
    add_includedirs("src/device_db_manager", "src/log")

target("transmission_manager_test")
    set_kind("binary")
    set_default(false)
    add_deps("transmission")
    add_files("tests/transmission_manager_test.cpp")
    add_includedirs("src", "src/log")

target("signal_negotiation_test")
    set_kind("binary")
    set_default(false)
    add_deps("negotiation")
    add_files("tests/signal_negotiation_test.cpp")
    add_includedirs("src", "src/device_db_manager", "src/log")

target("credential_queue_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/credential_queue_test.cpp", "src/device_auth_limiter.cpp")
    add_includedirs("src")

target("trusted_proxies_test")
    set_kind("binary")
    set_default(false)
    add_files("tests/trusted_proxies_test.cpp", "src/trusted_proxies.cpp")
    add_includedirs("src")

target("credential_server_fixture")
    set_kind("binary")
    set_default(false)
    add_deps("server")
    add_files("tests/credential_server_fixture.cpp")
    add_includedirs("src", "src/log", "src/device_db_manager")

target("turn_credentials_test")
    set_kind("binary")
    set_default(false)
    add_deps("negotiation")
    add_files("tests/turn_credentials_test.cpp")
    add_includedirs("src")

target("admin_auth_test")
    set_kind("binary")
    set_default(false)
    add_deps("admin")
    add_files("tests/admin_auth_test.cpp")
    add_includedirs("src/admin", "src/log")

target("admin_controller_test")
    set_kind("binary")
    set_default(false)
    add_deps("admin", "transmission", "device_db_manager", "presence")
    add_files("tests/admin_controller_test.cpp")
    add_includedirs("src", "src/admin", "src/device_db_manager", "src/log")
