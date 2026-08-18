// Copyright © 2023-2024 GothicKit Contributors.
// SPDX-License-Identifier: MIT
#pragma once
#include "Error.hh"
#include "Library.hh"
#include "Misc.hh"
#include "Mmap.hh"
#include "Stream.hh"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace zenkit {
	class VfsBrokenDiskError final : public Error {
	public:
		ZKINT explicit VfsBrokenDiskError(std::string const& signature);

		/// \brief Tag selecting the constructor which takes a complete message.
		struct Message {};

		/// \brief Constructs an error for a disk which is corrupt in some way other than its
		///        signature, using the given message verbatim.
		ZKINT VfsBrokenDiskError(Message, std::string const& message);
	};

	class VfsFileExistsError final : public Error {
	public:
		ZKINT explicit VfsFileExistsError(std::string const& name);
	};

	class VfsNotFoundError final : public Error {
	public:
		ZKINT explicit VfsNotFoundError(std::string const& name);
	};

	enum class VfsNodeType {
		DIRECTORY = 1,
		FILE = 2,
	};

	enum class VfsMountMode {
		FULL = 0, ///< Read or map the whole archive when mounting it.
		LAZY = 1, ///< Read only the catalog; file data is read on demand. Falls back to #FULL without pread().
	};

	struct VfsFileDescriptor {
		std::byte const* memory;
		std::size_t size;
		std::size_t raw_size; ///< The catalog entry size (uncompressed size for zipped files).
		bool zipped;          ///< Whether the file data is stored as a Union ZippedStream.

		/// \brief The archive this file's bytes are read from, or `nullptr` when \p memory holds them.
		///
		/// The handle owns the file descriptor and is shared by every descriptor pointing into the
		/// same archive, so the archive stays open exactly as long as some node still reads from it.
		std::shared_ptr<int> src_handle {};
		std::uint64_t src_off = 0; ///< Offset of the file data within \p src_handle.

		VfsFileDescriptor(std::byte const* mem, size_t len, bool del, bool zipped = false, size_t raw_size = 0);

#ifdef _ZK_WITH_PREAD
		/// \brief Constructs a descriptor that owns no memory and instead names where the bytes
		///        live in the archive on disk; open_read() reads exactly `size` bytes on demand.
		VfsFileDescriptor(std::shared_ptr<int> src_handle,
		                  std::uint64_t src_off,
		                  size_t len,
		                  bool zipped,
		                  size_t raw_size);
#endif
		VfsFileDescriptor(VfsFileDescriptor const& cpy);
		~VfsFileDescriptor() noexcept;

	private:
		size_t* refcnt;
	};

	class VfsNode;

	struct VfsNodeComparator {
		using is_transparent = std::true_type;

		ZKAPI [[nodiscard]] bool operator()(VfsNode const& a, VfsNode const& b) const noexcept;
		ZKAPI [[nodiscard]] bool operator()(VfsNode const& a, std::string_view b) const noexcept;
		ZKAPI [[nodiscard]] bool operator()(std::string_view a, VfsNode const& b) const noexcept;
	};

	class VfsNode {
		using ChildContainer = std::set<VfsNode, VfsNodeComparator>;

	public:
		[[nodiscard]] ZKAPI VfsNodeType type() const noexcept;
		[[nodiscard]] ZKAPI std::time_t time() const noexcept;
		[[nodiscard]] ZKAPI std::string const& name() const noexcept;

		[[nodiscard]] ZKAPI ChildContainer const& children() const;
		[[nodiscard]] ZKAPI VfsNode const* child(std::string_view name) const;
		[[nodiscard]] ZKAPI VfsNode* child(std::string_view name);

		ZKAPI VfsNode* create(VfsNode node);
		ZKAPI bool remove(std::string_view name);

		[[nodiscard]] ZKAPI std::unique_ptr<Read> open_read() const;

		[[nodiscard]] ZKAPI static VfsNode directory(std::string_view name);
		[[nodiscard]] ZKAPI static VfsNode file(std::string_view name, VfsFileDescriptor dev);

		[[nodiscard]] ZKAPI static VfsNode directory(std::string_view name, std::time_t ts);
		[[nodiscard]] ZKAPI static VfsNode file(std::string_view name, VfsFileDescriptor dev, std::time_t ts);

	protected:
		ZKAPI explicit VfsNode(std::string_view name, std::time_t ts);
		ZKAPI explicit VfsNode(std::string_view name, VfsFileDescriptor dev, std::time_t ts);

	private:
		std::string _m_name;
		std::time_t _m_time;
		std::variant<ChildContainer, VfsFileDescriptor> _m_data;
	};

	enum class VfsOverwriteBehavior {
		NONE = 0,  ///< Overwrite no conflicting nodes.
		ALL = 1,   ///< Overwrite all conflicting nodes.
		NEWER = 2, ///< Overwrite newer conflicting nodes.
		OLDER = 3, ///< Overwrite older conflicting nodes.
	};

	/// \brief An implementation of the virtual file system.
	/// \see https://zk.gothickit.dev/library/api/virtual-file-system/
	class Vfs {
	public:
		ZKAPI Vfs();

		/// \brief Get the root node of the file system structure.
		/// \return The root node of the file system structure.
		[[nodiscard]] ZKAPI VfsNode const& root() const noexcept;

		/// \brief Create all missing directories in the given path.
		/// \param path The path of the directory to create.
		/// \return The newly created directory.
		/// \throws VfsFileExistsError if a part of the given path already exists and is a file.
		ZKAPI VfsNode& mkdir(std::string_view path);

		/// \brief Delete the file or directory at the given path
		/// \param path The path of the node to delete.
		/// \return `true` if removal was successful and `false` if not (ie. the file could not be found).
		ZKAPI bool remove(std::string_view path);

		/// \brief Mount the given file system node into the given directory.
		///
		/// When the given \p node is a directory, it is merged with any existing directory with
		/// the same name in the given \p parent path.
		///
		/// \param node The file system node to mount.
		/// \param parent The path of the parent node to mount into.
		/// \param overwrite The behavior of the system when conflicting files are found.
		/// \throws VfsNotFoundError if the given \p parent node could not be found.
		/// \throws VfsFileExistsError if the given parent node is not a directory.
		ZKAPI void mount(VfsNode node, //
		                 std::string_view parent,
		                 VfsOverwriteBehavior overwrite = VfsOverwriteBehavior::ALL);

		/// \brief Mount the disk file at the given host path into the file system.
		///
		/// The disk contents are mounted at the root node of the file system and existing
		/// directories are merged together.
		///
		/// \param host The path of the disk to mount.
		/// \param overwrite The behavior of the system when conflicting files are found.
		/// \param mode Whether to read the whole archive up front or only its catalog.
		/// \throws VfsBrokenDiskError if the disk file is corrupted or invalid and thus, can't be loaded.
		/// \throws std::runtime_error if the disk file can't be opened or read.
		/// \see #mount_disk(buffer, VfsOverwriteBehavior)
		ZKAPI void mount_disk(std::filesystem::path const& host,
		                      VfsOverwriteBehavior overwrite = VfsOverwriteBehavior::OLDER,
		                      VfsMountMode mode = VfsMountMode::FULL);

		/// \brief Mount the disk file in the given buffer into the file system.
		///
		/// The disk contents are mounted at the root node of the file system and existing
		/// directories are merged together.
		///
		/// \param buf A buffer containing the disk file contents.
		/// \param overwrite The behavior of the system when conflicting files are found.
		/// \throws VfsBrokenDiskError if the disk file is corrupted or invalid and thus, can't be loaded.
		ZKAPI void mount_disk(Read* buf, VfsOverwriteBehavior overwrite = VfsOverwriteBehavior::OLDER);

		/// \brief Mount a file or directory from the host file system into the Vfs.
		/// \note If a path to a directory is provided, only its children are mounted, not the directory itself.
		/// \param host The path of the file or directory to mount.
		/// \param parent The path of the parent node to mount into.
		/// \param overwrite The behavior of the system when conflicting files are found.
		/// \throws VfsNotFoundError if the given \p parent node could not be found.
		/// \throws VfsFileExistsError if the given parent node is not a directory.
		ZKAPI void mount_host(std::filesystem::path const& host,
		                      std::string_view parent,
		                      VfsOverwriteBehavior overwrite = VfsOverwriteBehavior::ALL);

		/// \brief Resolve the given path in the Vfs to a file system node.
		/// \param path The path to the node to resolve.
		/// \return The node at the given path or `nullptr` if the path could not be resolved.
		[[nodiscard]] ZKAPI VfsNode const* resolve(std::string_view path) const noexcept;

		/// \brief Resolve the given path in the Vfs to a file system node.
		/// \param path The path to the node to resolve.
		/// \return The node at the given path or `nullptr` if the path could not be resolved.
		[[nodiscard]] ZKAPI VfsNode* resolve(std::string_view path) noexcept;

		/// \brief Find the first node with the given name in the Vfs.
		/// \param name The name of the node to find.
		/// \return The node with the given name or `nullptr` if no node with the given name was found.
		[[nodiscard]] ZKAPI VfsNode const* find(std::string_view name) const noexcept;

		/// \brief Find the first node with the given name in the Vfs.
		/// \param name The name of the node to find.
		/// \return The node with the given name or `nullptr` if no node with the given name was found.
		[[nodiscard]] ZKAPI VfsNode* find(std::string_view name) noexcept;

		/// \brief Save the Vfs contents as an uncompressed VDF archive.
		/// \param w The output stream to write the VDF archive to.
		/// \param version The game version determining the VDF signature format.
		/// \param unix_t The timestamp to store in the VDF header. If 0, the current time is used.
		ZKAPI void save(Write* w, GameVersion version, time_t unix_t = 0) const;

		/// \brief Save the Vfs contents as a compressed VDF archive (Union ZippedStream format).
		///
		/// File data is written as ZippedStream blocks (volume flag 0xA0).
		/// Audio files (.WAV, .OGG) are always stored uncompressed, following Union's convention.
		///
		/// \param w The output stream to write the VDF archive to.
		/// \param version The game version determining the VDF signature format.
		/// \param unix_t The timestamp to store in the VDF header. If 0, the current time is used.
#ifdef _ZK_WITH_ZIPPED_VDF
		ZKAPI void save_compressed(Write* w, GameVersion version, time_t unix_t = 0) const;
#endif

	private:
		/// \param buf A buffer holding the header and catalog, and for a FULL mount the file data too.
		/// \param size The size of \p buf, which bounds catalog parsing in both modes.
		/// \param src_handle When set, file data is read from this archive rather than from \p buf.
		/// \param src_size Size of the archive behind \p src_handle, which bounds the entries when
		///        \p buf holds only the catalog.
		ZKINT void mount_disk(std::byte const* buf,
		                      std::size_t size,
		                      VfsOverwriteBehavior overwrite,
		                      std::shared_ptr<int> const& src_handle = nullptr,
		                      std::size_t src_size = 0);
		ZKINT void save_internal(Write* w, GameVersion version, time_t unix_t, bool compressed) const;

		VfsNode _m_root;
		std::vector<std::unique_ptr<std::byte[]>> _m_data;

#ifdef _ZK_WITH_MMAP
		std::vector<Mmap> _m_data_mapped;
#endif
	};
} // namespace zenkit
