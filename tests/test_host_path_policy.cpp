#include <catch2/catch_test_macros.hpp>

#include <tm_session/host_file_server.h>

#include <QDir>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

using opentm::tm_ui::host_file_server;
TEST_CASE("a transfer authorises its path and its ancestors", "[host_paths]") {
    const auto chain = host_file_server::transfer_path_chain("C:/Users/dev/Desktop/downloads/boot_plugins.txt");

    CHECK(chain.contains("C:/Users/dev/Desktop/downloads/boot_plugins.txt"));
    // the target stats its way down before opening, so these must resolve too
    CHECK(chain.contains("C:/Users/dev/Desktop/downloads"));
    CHECK(chain.contains("C:/Users/dev/Desktop"));
    CHECK(chain.contains("C:/Users/dev"));
    CHECK(chain.contains("C:/Users"));

    SECTION("the walk reaches the drive root, which the target does ask for") {
        CHECK(chain.contains("C:/"));
    }

    SECTION("a sibling of the authorised file is not authorised") {
        CHECK_FALSE(chain.contains("C:/Users/dev/Desktop/downloads/secrets.txt"));
        CHECK_FALSE(chain.contains("C:/Users/other"));
    }

    SECTION("backslashes reach the same set") {
        const auto win = host_file_server::transfer_path_chain("C:\\Users\\dev\\Desktop\\downloads\\boot_plugins.txt");
        CHECK(win == chain);
    }
}

TEST_CASE("a bare drive letter is absolute and means its root", "[host_paths]") {
    CHECK(host_file_server::looks_absolute("C:"));
    CHECK(host_file_server::looks_absolute("C:/"));
    CHECK(host_file_server::looks_absolute("C:/Users"));
    CHECK(host_file_server::looks_absolute("/dev_hdd0"));

    CHECK(host_file_server::normalise_host_path("C:") == "C:/");
    CHECK(host_file_server::normalise_host_path("C:/") == "C:/");
    CHECK(host_file_server::normalise_host_path("C:\\") == "C:/");
}

TEST_CASE("relative paths stay relative", "[host_paths]") {
    CHECK_FALSE(host_file_server::looks_absolute("EBOOT.BIN"));
    CHECK_FALSE(host_file_server::looks_absolute("USRDIR/EBOOT.BIN"));
    CHECK_FALSE(host_file_server::looks_absolute("PS3SETTINGS.SFT"));
    CHECK_FALSE(host_file_server::looks_absolute(""));
    CHECK_FALSE(host_file_server::looks_absolute("1:foo"));
}

TEST_CASE("normalisation collapses traversal before any check", "[host_paths]") {
    CHECK(host_file_server::normalise_host_path("C:/a/b/../c") == "C:/a/c");
    CHECK(host_file_server::normalise_host_path("C:/a/./b") == "C:/a/b");

    const auto chain = host_file_server::transfer_path_chain("C:/a/b/../c/f.txt");
    CHECK(chain.contains("C:/a/c/f.txt"));
    CHECK_FALSE(chain.contains("C:/a/b"));
}

#ifndef Q_OS_WIN
TEST_CASE("a path from the root of this computer", "[host_paths]") {
    using access = host_file_server::access;
    QTemporaryDir tmp;
    const QString base = QDir(tmp.path()).canonicalPath();
    QDir(base).mkpath("served/sub");
    QDir(base).mkpath("served2");
    QDir(base).mkpath("outside");
    const QString served = base + "/served";
    host_file_server files(nullptr);
    files.set_file_server_dir(served);

    SECTION("is found in the served folder") {
        // this is how "/host_root/..." arrives
        CHECK(files.resolve(served + "/sub/a.txt") == served + "/sub/a.txt");
        CHECK(files.resolve(served) == served);
        CHECK(files.resolve("/" + served + "/a.txt") == served + "/a.txt");
        CHECK(files.resolve(base + "/outside/../served/a.txt") == served + "/a.txt");
    }

    SECTION("is not found outside of it") {
        for (const auto& p : {base + "/outside/a.txt", base + "/served2/a.txt", served + "/../outside/a.txt", base}) {
            const auto found = files.resolve(p);
            CHECK((found.isEmpty() || found.startsWith(served + "/")));
            CHECK(found != p);
        }
    }

    SECTION("other paths are the same as before") {
        CHECK(files.resolve("a.txt") == served + "/a.txt");
        CHECK(files.resolve("/a.txt") == served + "/a.txt");
        CHECK(files.resolve("/app_home/a.txt") == served + "/a.txt");
        CHECK(files.resolve("/app_home") == served);
        CHECK(files.resolve("/") == served);
        CHECK(files.resolve("") == served);
        CHECK(files.resolve("../outside/a.txt").isEmpty());
    }

    SECTION("everything is found if the root is served") {
        files.set_file_server_dir("/");
        CHECK(files.resolve(base + "/outside/a.txt") == base + "/outside/a.txt");
        CHECK(files.resolve("/") == "/");
    }

    SECTION("a relative folder can be served") {
        const auto before = QDir::currentPath();
        QDir::setCurrent(base);
        files.set_file_server_dir("served");
        QDir::setCurrent(before);
        CHECK(files.file_server_dir() == served);
    }

    SECTION("a transferred file is found, and the folders above it can only be looked at") {
        files.authorise_transfer_path(base + "/outside/a.txt");
        CHECK(files.resolve(base + "/outside/a.txt") == base + "/outside/a.txt");
        CHECK(files.resolve(base + "/outside", access::look) == base + "/outside");
        CHECK(files.resolve(base + "/outside") != base + "/outside");
        CHECK(files.resolve(base + "/outside/b.txt", access::look) != base + "/outside/b.txt");
        // the same without the slash is below the served folder
        CHECK(files.resolve(base.mid(1) + "/outside/a.txt") == served + base + "/outside/a.txt");
    }

    SECTION("a refused folder is not made below the served one") {
        const auto mkdir = [&files](const QString& path) {
            const auto body = opentm::tm_core::build_drfp(opentm::tm_core::drfp_code::mkdir, 1, QByteArray(8, '\0') + path.toUtf8() + '\0');
            opentm::tm_core::deci3_frame f;
            f.category = 0x0110;
            const auto* b = reinterpret_cast<const std::byte*>(body.constData());
            f.payload.assign(b, b + body.size());
            files.on_frame_received(f);
        };
        mkdir(base + "/outside/new");
        CHECK(QDir(served).entryList(QDir::Dirs | QDir::NoDotAndDotDot) == QStringList{"sub"});
        CHECK_FALSE(QDir(base + "/outside/new").exists());
        mkdir(served + "/new");
        CHECK(QDir(served + "/new").exists());
        mkdir("a/b");
        CHECK(QDir(served + "/a/b").exists());
    }
}
#endif
