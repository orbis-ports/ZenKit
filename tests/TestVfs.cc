// Copyright © 2023 GothicKit Contributors.
// SPDX-License-Identifier: MIT
#include <zenkit/Stream.hh>
#include <zenkit/Vfs.hh>

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <stack>
#include <stdexcept>
#include <string>
#include <vector>

void check_vfs(zenkit::Vfs const& vdf) {
	// Checks if all entries are here

	auto const& roots = vdf.root().children();
	CHECK_EQ(roots.size(), 3);

	auto const* config_yml = vdf.find("config.yml");
	CHECK_NE(config_yml, nullptr);
	CHECK(config_yml->type() == zenkit::VfsNodeType::FILE);

	auto const* readme_md = vdf.find("readme.md");
	CHECK_NE(readme_md, nullptr);
	CHECK(readme_md->type() == zenkit::VfsNodeType::FILE);

	auto const* licenses_dir = vdf.find("licenses");
	CHECK_NE(licenses_dir, nullptr);
	CHECK(licenses_dir->type() == zenkit::VfsNodeType::DIRECTORY);
	CHECK_EQ(licenses_dir->children().size(), 2);

	auto const* mit_md = vdf.find("MIT.MD");
	CHECK_NE(mit_md, nullptr);
	CHECK(mit_md->type() == zenkit::VfsNodeType::FILE);

	auto const* gpl_dir = licenses_dir->child("gpl");
	CHECK_NE(gpl_dir, nullptr);
	CHECK(gpl_dir->type() == zenkit::VfsNodeType::DIRECTORY);
	CHECK_EQ(gpl_dir->children().size(), 2);

	auto const* lgpl_md = gpl_dir->child("lgpl-3.0.md");
	CHECK_EQ(gpl_dir->child("lgpl"), nullptr);
	CHECK_NE(lgpl_md, nullptr);
	CHECK(lgpl_md->type() == zenkit::VfsNodeType::FILE);

	auto const* gpl_md = vdf.find("gpl-3.0.MD");
	CHECK_NE(gpl_md, nullptr);
	CHECK(gpl_md->type() == zenkit::VfsNodeType::FILE);

	CHECK_NE(vdf.find("lGpL-3.0.Md"), nullptr);
	CHECK_EQ(vdf.find("nonexistent"), nullptr);
	CHECK_NE(vdf.find("liceNSES"), nullptr);
	CHECK_EQ(vdf.find(""), nullptr);

	CHECK_NE(vdf.resolve("licEnSES/GPL/gpl-3.0.md"), nullptr);
	CHECK_EQ(vdf.resolve("licEnSES/GPL/nonexistent"), nullptr);
	CHECK_NE(vdf.resolve("/LICENSES"), nullptr);
	CHECK_NE(vdf.resolve(""), nullptr);
	CHECK_NE(vdf.resolve("/"), nullptr);

	// Ignores trailing whitespace (see #75)
	CHECK_NE(vdf.find("config.yml "), nullptr);
	CHECK_NE(vdf.resolve("licEnSES /GPL/gpl-3.0.md "), nullptr);
}

static std::vector<std::byte> read_node(zenkit::VfsNode const& node) {
	auto reader = node.open_read();
	reader->seek(0, zenkit::Whence::END);
	auto size = reader->tell();
	reader->seek(0, zenkit::Whence::BEG);

	std::vector<std::byte> data(size);
	if (size > 0) reader->read(data.data(), size);
	return data;
}

/// Checks that every file in the disk reads back the same bytes it does when the whole archive
/// was loaded up front, which is what a lazy mount has to be indistinguishable from.
static void check_vfs_contents_match(zenkit::Vfs const& lazy, zenkit::Vfs const& full) {
	std::stack<std::pair<zenkit::VfsNode const*, zenkit::VfsNode const*>> nodes {{{&lazy.root(), &full.root()}}};

	size_t files = 0;
	while (!nodes.empty()) {
		auto [a, b] = nodes.top();
		nodes.pop();

		REQUIRE_EQ(a->children().size(), b->children().size());
		for (auto& child : a->children()) {
			auto const* other = b->child(child.name());
			REQUIRE_NE(other, nullptr);
			REQUIRE(child.type() == other->type());

			if (child.type() == zenkit::VfsNodeType::DIRECTORY) {
				nodes.push({&child, other});
			} else {
				CHECK_EQ(read_node(child), read_node(*other));
				files += 1;
			}
		}
	}

	CHECK_EQ(files, 5);
}

/// Writes a copy of the given disk with a patch applied, so that the malformed archives the
/// parser has to survive don't have to be checked in as samples.
static std::filesystem::path patch_disk(std::string const& name,
                                        std::vector<std::pair<size_t, std::vector<unsigned char>>> const& patches) {
	std::vector<char> data;
	{
		std::ifstream in {"./samples/basic.vdf", std::ios::binary | std::ios::ate};
		REQUIRE(in.good());
		data.resize(static_cast<size_t>(in.tellg()));
		in.seekg(0);
		in.read(data.data(), static_cast<std::streamsize>(data.size()));
	}

	for (auto& [offset, bytes] : patches) {
		REQUIRE_LE(offset + bytes.size(), data.size());
		for (size_t i = 0; i < bytes.size(); ++i) {
			data[offset + i] = static_cast<char>(bytes[i]);
		}
	}

	auto path = std::filesystem::temp_directory_path() / name;
	std::ofstream out {path, std::ios::binary | std::ios::trunc};
	out.write(data.data(), static_cast<std::streamsize>(data.size()));
	return path;
}

/// Writes the given files into an uncompressed disk on the host file system.
static std::filesystem::path write_disk(std::string const& name,
                                        std::vector<std::pair<std::string, std::vector<std::byte>>> const& files) {
	auto vfs = zenkit::Vfs {};

	for (auto& [file_name, data] : files) {
		vfs.mount(zenkit::VfsNode::file(file_name, zenkit::VfsFileDescriptor {data.data(), data.size(), false}), "/");
	}

	std::vector<std::byte> disk;
	{
		auto writer = zenkit::Write::to(&disk);
		vfs.save(writer.get(), zenkit::GameVersion::GOTHIC_2);
	}

	auto path = std::filesystem::temp_directory_path() / name;
	std::ofstream out {path, std::ios::binary | std::ios::trunc};
	out.write(reinterpret_cast<char const*>(disk.data()), static_cast<std::streamsize>(disk.size()));
	return path;
}

static std::vector<std::byte> make_pattern(size_t size, uint8_t seed) {
	std::vector<std::byte> data(size);
	for (size_t i = 0; i < size; ++i) {
		data[i] = static_cast<std::byte>((seed + i * 31 + i / 251) & 0xFF);
	}
	return data;
}

/// The process's resident set in bytes, or 0 where it can't be determined.
static size_t resident_bytes() {
	std::ifstream statm {"/proc/self/statm"};
	if (!statm.good()) return 0;

	size_t total = 0;
	size_t resident = 0;
	statm >> total >> resident;
	if (!statm.good()) return 0;

	return resident * static_cast<size_t>(4096);
}

TEST_SUITE("Vfs") {
	TEST_CASE("Vfs.mount_disk(GOTHIC?)") {
		auto vdf = zenkit::Vfs {};
		vdf.mount_disk("./samples/basic.vdf");
		check_vfs(vdf);
	}

	TEST_CASE("Vfs.mount_disk(LAZY)") {
		auto lazy = zenkit::Vfs {};
		lazy.mount_disk("./samples/basic.vdf", zenkit::VfsOverwriteBehavior::OLDER, zenkit::VfsMountMode::LAZY);
		check_vfs(lazy);

		auto full = zenkit::Vfs {};
		full.mount_disk("./samples/basic.vdf");
		check_vfs_contents_match(lazy, full);
	}

	TEST_CASE("Vfs.mount_disk(LAZY) rejects a disk it cannot open") {
		auto vdf = zenkit::Vfs {};

		// A full mount reports this as a std::runtime_error, and which exception a caller has to
		// catch must not depend on the mount mode.
		CHECK_THROWS_AS(vdf.mount_disk("./samples/nonexistent.vdf",
		                               zenkit::VfsOverwriteBehavior::OLDER,
		                               zenkit::VfsMountMode::LAZY),
		                std::runtime_error);
	}

	TEST_CASE("Vfs.mount_disk(LAZY) rejects a disk which is not a disk") {
		auto vdf = zenkit::Vfs {};

		// The signature has to be checked before anything is sized from the header, or the entry
		// count read out of arbitrary bytes decides how much memory gets allocated.
		CHECK_THROWS_AS(vdf.mount_disk("./samples/basic.vdf.dir/config.yml",
		                               zenkit::VfsOverwriteBehavior::OLDER,
		                               zenkit::VfsMountMode::LAZY),
		                zenkit::VfsBrokenDiskError);
	}

	TEST_CASE("Vfs.mount_disk(LAZY) tolerates a swapped entry count") {
		// Every disk ZenKit wrote before 51540d8 has the entry and file counts the wrong way
		// round, which leaves the catalog looking shorter than it is.
		auto path =
		    patch_disk("zenkit-swapped-counts.vdf", {{272, {0x05, 0x00, 0x00, 0x00}}, {276, {0x07, 0x00, 0x00, 0x00}}});

		auto lazy = zenkit::Vfs {};
		lazy.mount_disk(path, zenkit::VfsOverwriteBehavior::OLDER, zenkit::VfsMountMode::LAZY);
		check_vfs(lazy);

		std::filesystem::remove(path);
	}

	TEST_CASE("Vfs.mount_disk(LAZY) rejects a directory pointing outside the catalog") {
		// Entry 0 is the LICENSES directory; its offset is the index of its first child. Pointing
		// it past the catalog must not silently adopt whatever entries follow it instead.
		auto path = patch_disk("zenkit-bad-directory.vdf", {{360, {0xFF, 0xFF, 0x00, 0x00}}});

		auto lazy = zenkit::Vfs {};
		CHECK_THROWS_AS(lazy.mount_disk(path, zenkit::VfsOverwriteBehavior::OLDER, zenkit::VfsMountMode::LAZY),
		                zenkit::VfsBrokenDiskError);

		auto full = zenkit::Vfs {};
		CHECK_THROWS_AS(full.mount_disk(path), zenkit::VfsBrokenDiskError);

		std::filesystem::remove(path);
	}

	TEST_CASE("Vfs.mount_disk(LAZY) closes the disk when the mount is dropped") {
		if (!std::filesystem::exists("/proc/self/fd")) return;

		auto count_fds = [] {
			size_t n = 0;
			for ([[maybe_unused]] auto& e : std::filesystem::directory_iterator {"/proc/self/fd"}) {
				n += 1;
			}
			return n;
		};

		auto before = count_fds();
		for (int i = 0; i < 8; ++i) {
			auto vdf = zenkit::Vfs {};
			vdf.mount_disk("./samples/basic.vdf", zenkit::VfsOverwriteBehavior::OLDER, zenkit::VfsMountMode::LAZY);
			check_vfs(vdf);
		}

		CHECK_EQ(count_fds(), before);
	}

	TEST_CASE("Vfs.open_read(LAZY) streams a file which outgrows its buffer") {
		// Larger than the reader's internal buffer, so this covers refilling it, reads served
		// straight out of it, and reads big enough to bypass it entirely.
		auto data = make_pattern(100'000, 0x3B);
		auto path = write_disk("zenkit-streamed.vdf", {{"BIG.BIN", data}});

		auto lazy = zenkit::Vfs {};
		lazy.mount_disk(path, zenkit::VfsOverwriteBehavior::OLDER, zenkit::VfsMountMode::LAZY);

		auto const* node = lazy.find("BIG.BIN");
		REQUIRE_NE(node, nullptr);

		SUBCASE("in small pieces") {
			auto reader = node->open_read();
			std::vector<std::byte> read_back;

			std::byte chunk[7];
			while (true) {
				auto n = reader->read(chunk, sizeof chunk);
				if (n == 0) break;
				read_back.insert(read_back.end(), chunk, chunk + n);
			}

			CHECK_EQ(read_back, data);
			CHECK(reader->eof());
		}

		SUBCASE("in one piece") {
			auto reader = node->open_read();
			std::vector<std::byte> read_back(data.size());
			CHECK_EQ(reader->read(read_back.data(), read_back.size()), data.size());
			CHECK_EQ(read_back, data);
		}

		SUBCASE("out of order") {
			auto reader = node->open_read();

			reader->seek(0, zenkit::Whence::END);
			CHECK_EQ(reader->tell(), data.size());

			// A seek backwards has to invalidate whatever the reader buffered ahead of it.
			for (size_t offset : {90'000u, 8u, 50'000u, 99'990u}) {
				reader->seek(static_cast<std::ptrdiff_t>(offset), zenkit::Whence::BEG);
				CHECK_EQ(reader->tell(), offset);

				std::vector<std::byte> got(10);
				auto n = reader->read(got.data(), got.size());
				got.resize(n);

				CHECK_EQ(got, std::vector<std::byte>(data.begin() + offset, data.begin() + offset + n));
			}

			// Past the end is ignored rather than clamped, which is what ReadMemory does.
			reader->seek(0, zenkit::Whence::BEG);
			reader->seek(static_cast<std::ptrdiff_t>(data.size() + 1), zenkit::Whence::BEG);
			CHECK_EQ(reader->tell(), 0);
		}

		std::filesystem::remove(path);
	}

#ifdef _ZK_WITH_PREAD
	TEST_CASE("Vfs.mount_disk(LAZY) keeps file data off the heap") {
		if (resident_bytes() == 0) return;

		// Four files of 4 MiB each: a mount which loaded file data, or a reader which slurped a
		// whole file to hand back its first bytes, would show up against this.
		std::vector<std::pair<std::string, std::vector<std::byte>>> files;
		for (int i = 0; i < 4; ++i) {
			files.emplace_back("BULK" + std::to_string(i) + ".BIN",
			                   make_pattern(4 * 1024 * 1024, static_cast<uint8_t>(i)));
		}

		auto path = write_disk("zenkit-bulk.vdf", files);
		files.clear();
		files.shrink_to_fit();

		auto before = resident_bytes();

		auto lazy = zenkit::Vfs {};
		lazy.mount_disk(path, zenkit::VfsOverwriteBehavior::OLDER, zenkit::VfsMountMode::LAZY);

		std::vector<std::unique_ptr<zenkit::Read>> readers;
		for (int i = 0; i < 4; ++i) {
			auto const* node = lazy.find("BULK" + std::to_string(i) + ".BIN");
			REQUIRE_NE(node, nullptr);

			// Held open at the same time, so a per-reader copy would accumulate.
			readers.push_back(node->open_read());

			std::byte head[16];
			CHECK_EQ(readers.back()->read(head, sizeof head), sizeof head);
		}

		// Below the size of a single file, so even one reader slurping its whole entry fails here.
		auto after = resident_bytes();
		CHECK_LT(after - before, 2u * 1024 * 1024);

		readers.clear();
		std::filesystem::remove(path);
	}
#endif

	TEST_CASE("Vfs.open_read(LAZY) reads an empty file") {
		auto vfs = zenkit::Vfs {};
		auto* root = const_cast<zenkit::VfsNode*>(&vfs.root());
		root->create(zenkit::VfsNode::file("EMPTY.BIN", zenkit::VfsFileDescriptor {nullptr, 0, false}));

		std::vector<std::byte> disk;
		{
			auto writer = zenkit::Write::to(&disk);
			vfs.save(writer.get(), zenkit::GameVersion::GOTHIC_2);
		}

		auto path = std::filesystem::temp_directory_path() / "zenkit-empty-file.vdf";
		{
			std::ofstream out {path, std::ios::binary | std::ios::trunc};
			out.write(reinterpret_cast<char const*>(disk.data()), static_cast<std::streamsize>(disk.size()));
		}

		auto lazy = zenkit::Vfs {};
		lazy.mount_disk(path, zenkit::VfsOverwriteBehavior::OLDER, zenkit::VfsMountMode::LAZY);

		auto const* node = lazy.find("EMPTY.BIN");
		REQUIRE_NE(node, nullptr);

		std::byte buf[4] {};
		CHECK_EQ(node->open_read()->read(buf, sizeof buf), 0);

		std::filesystem::remove(path);
	}

	TEST_CASE("Vfs.mount_host(GOTHIC?)") {
		auto vdf = zenkit::Vfs {};
		vdf.mount_host("./samples/basic.vdf.dir", "/");
		check_vfs(vdf);
	}

#ifdef _ZK_WITH_ZIPPED_VDF
	TEST_CASE("Vfs.mount_disk(basic_zipped)") {
		auto vdf = zenkit::Vfs {};
		vdf.mount_disk("./samples/basic_zipped.vdf");
		check_vfs(vdf);
	}

	TEST_CASE("Vfs.mount_disk(basic_zipped, LAZY)") {
		auto lazy = zenkit::Vfs {};
		lazy.mount_disk("./samples/basic_zipped.vdf", zenkit::VfsOverwriteBehavior::OLDER, zenkit::VfsMountMode::LAZY);
		check_vfs(lazy);

		// The lazily read bytes still have to go through the ZippedStream, so this compares
		// decompressed contents, not the blocks on disk.
		auto full = zenkit::Vfs {};
		full.mount_disk("./samples/basic_zipped.vdf");
		check_vfs_contents_match(lazy, full);
	}

	TEST_CASE("Vfs.save_compressed") {
		// Build a VFS from scratch with various file types and sizes.
		auto vfs = zenkit::Vfs {};

		// Helper: create a byte pattern of the given size.
		auto make_data = [](size_t size, uint8_t seed) {
			std::vector<std::byte> data(size);
			for (size_t i = 0; i < size; i++) {
				data[i] = static_cast<std::byte>((seed + i * 7 + i / 256) & 0xFF);
			}
			return data;
		};

		struct TestFile {
			std::string path; // directory path (empty for root)
			std::string name;
			std::vector<std::byte> data;
		};

		std::vector<TestFile> test_files = {
		    // Small file — fits in a single block
		    {"", "README.TXT", make_data(128, 0x41)},
		    // File exactly one block (8192 bytes)
		    {"", "ONEBLOCK.BIN", make_data(8192, 0x10)},
		    // Multi-block file — spans several ZippedStream blocks
		    {"SCRIPTS", "STARTUP.D", make_data(25000, 0x55)},
		    // Large compressible data (repeating pattern)
		    {"MESHES", "WORLD.MRM", std::vector<std::byte>(50000, std::byte {0xAB})},
		    // Audio file — should be stored raw even in compressed mode
		    {"SOUND", "THEME.WAV", make_data(4096, 0xCC)},
		    // Another audio format
		    {"SOUND", "VOICE.OGG", make_data(2048, 0xDD)},
		    // File in a nested directory
		    {"TEXTURES/_COMPILED", "STONE.TEX", make_data(16384, 0x77)},
		};

		// Create directory structure and add files
		for (auto& tf : test_files) {
			zenkit::VfsNode* parent = nullptr;
			if (tf.path.empty()) {
				parent = const_cast<zenkit::VfsNode*>(&vfs.root());
			} else {
				parent = &vfs.mkdir(tf.path);
			}

			parent->create(
			    zenkit::VfsNode::file(tf.name, zenkit::VfsFileDescriptor {tf.data.data(), tf.data.size(), false}));
		}

		// Save as compressed VDF
		std::vector<std::byte> compressed_output;
		{
			auto writer = zenkit::Write::to(&compressed_output);
			vfs.save_compressed(writer.get(), zenkit::GameVersion::GOTHIC_2);
		}
		CHECK_GT(compressed_output.size(), 0);

		// Also save uncompressed for size comparison
		std::vector<std::byte> normal_output;
		{
			auto writer = zenkit::Write::to(&normal_output);
			vfs.save(writer.get(), zenkit::GameVersion::GOTHIC_2);
		}

		// Compressed should be smaller (the repeating-pattern file compresses well)
		CHECK_LT(compressed_output.size(), normal_output.size());

		// Reload the compressed VDF and verify every file
		auto vfs_loaded = zenkit::Vfs {};
		auto rd = zenkit::Read::from(&compressed_output);
		vfs_loaded.mount_disk(rd.get());

		for (auto const& tf : test_files) {
			auto const* node = vfs_loaded.find(tf.name);
			REQUIRE_NE(node, nullptr);
			REQUIRE(node->type() == zenkit::VfsNodeType::FILE);

			auto reader = node->open_read();
			reader->seek(0, zenkit::Whence::END);
			auto sz = reader->tell();
			reader->seek(0, zenkit::Whence::BEG);

			CHECK_EQ(sz, tf.data.size());

			std::vector<std::byte> buf(sz);
			reader->read(buf.data(), sz);
			CHECK_EQ(buf, tf.data);
		}

		// Also reload the uncompressed VDF and cross-verify
		auto vfs_normal = zenkit::Vfs {};
		auto rd2 = zenkit::Read::from(&normal_output);
		vfs_normal.mount_disk(rd2.get());

		for (auto const& tf : test_files) {
			auto const* node = vfs_normal.find(tf.name);
			REQUIRE_NE(node, nullptr);

			auto reader = node->open_read();
			reader->seek(0, zenkit::Whence::END);
			auto sz = reader->tell();
			reader->seek(0, zenkit::Whence::BEG);

			CHECK_EQ(sz, tf.data.size());

			std::vector<std::byte> buf(sz);
			reader->read(buf.data(), sz);
			CHECK_EQ(buf, tf.data);
		}
	}
#endif // _ZK_WITH_ZIPPED_VDF
}
