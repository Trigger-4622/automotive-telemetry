/**
 * @file LittleFS.h
 * @brief In-memory LittleFS for the host tests, with the fault injection the
 *        config code must survive: a full flash (short writes), a layer
 *        that refuses to rename over an existing file, and a mount that fails
 *        (begin(true) then formats, as the core does - erasing everything).
 */
#pragma once
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace simfs {
extern std::map<std::string, std::string> files;
extern long writeBudget;         ///< Bytes left before "flash full"; <0 = unlimited.
extern bool renameOverwrites;    ///< LittleFS semantics; false = fallback path.
extern bool mountOk;              ///< false: no partition at all, nothing mounts.
extern int  mountFails;          ///< Mounts that fail before one works (a glitch at power-up).
extern bool blank;               ///< Never formatted: mounts only after a format.
extern int  formats;             ///< Formats done - each one erases every file.
/** Files a reader holds open (a portal download): esp_littlefs will not
 *  unlink a file with an open descriptor, so remove() fails for these. */
extern std::set<std::string> held;
extern int  renames, removes;
extern int  noSpace;             ///< Writes refused: the partition full (LFS_ERR_NOSPC).
extern size_t totalBytes;        ///< Partition size LittleFS reports (1.5 MB).
size_t usedBytes();              ///< What the files take, with LittleFS's block rounding.
/** @name The drive logs' own partition ("logs", the upper 8 MB of the flash)
 *  Its files sit in the same map with "@logs" before their path (logKey()),
 *  so a test sees both partitions at once.
 *  @{ */
extern bool   logsPartition;     ///< In the partition table (false = the old table).
extern bool   logsBlank;         ///< Never formatted: the first boot after the update.
extern int    logsMountFails;    ///< Mounts that fail before one works.
extern int    logsFormats;       ///< Formats of it - each erases every log.
extern size_t logsBytes;         ///< Its size (8 MB).
/** Its bytes, as esp_partition_* sees them (allocated on first use, erased:
 *  0xFF). Only the raw recorder writes them; LittleFS's files stay in the map
 *  above, and its format leaves a superblock mark at offset 0. */
extern std::vector<uint8_t> logsRaw;
std::vector<uint8_t> &logsRawBytes();
extern int    flashWriteViolations;   ///< Writes that would have set a cleared bit.
extern uint64_t logsErasedBytes;      ///< Erased through esp_partition_erase_range.
extern uint64_t logsWrittenBytes;     ///< Written through esp_partition_write.
std::string logKey(const std::string &path);   ///< "/log/00001.tlg" there.
size_t usedBytesOf(const std::string &prefix); ///< "" = the settings partition.
/** @} */
/** @name What the real flash costs
 *  With @ref timed on; off (the default) it costs nothing, as before. An erase
 *  stops both cores and the CAN interrupt with them: 35 ms a 4 KB block on the
 *  car (30 to 46 in its black box of 2026-12-04), during which the controller's
 *  FIFO keeps five frames and the rest are lost (sim::flashDeafUntilUs). A write
 *  erases as littlefs does: a block for each the file begins, and one more to
 *  copy its last one to when that is part full and the file was closed since.
 *  Opening an entry of a directory (3 ms) and walking the used blocks of the
 *  partition for usedBytes() or totalBytes() (0.45 ms each) take the time of
 *  whoever asked - the holes in the car's drive logs of 2026-12-02. Counted
 *  with it off, too.
 *  @{ */
extern bool timed;
extern int  erases, walks, entries;
extern int  logErases;                         ///< Of the erases, the logs' own partition's.
void costUs(uint64_t us);                      ///< The caller waits, if timed.
void eraseBlocks(int n);
/** @} */
}

class File {
public:
    File() {}
    explicit operator bool() const { return _st != nullptr; }
    int read();
    size_t readBytes(char *buf, size_t len);
    int available();
    size_t write(uint8_t b);
    size_t write(const uint8_t *buf, size_t len);
    size_t read(uint8_t *buf, size_t len) { return readBytes((char *)buf, len); }
    bool seek(uint32_t pos);    ///< From the start; past the end it fails, as LittleFS's does for reading.
    size_t size() const;
    void close();
    /** @name Directories: a path that files live under. @{ */
    bool isDirectory() const { return _st && _st->dir; }
    File openNextFile();
    const char *name() const;   ///< Without the directory, as core 2.x gives it.
    const char *path() const { return _st ? _st->path.c_str() : ""; }
    /** @} */
private:
    friend class LittleFSFS;
    struct State { std::string path, data; size_t pos = 0; bool writing = false; bool open = true;
                   bool dir = false; std::vector<std::string> list; size_t next = 0;
                   bool reopened = false; /**< For appending, nothing written since. */ };
    std::shared_ptr<State> _st;
};

class LittleFSFS {
public:
    /** As the core's: @p partitionLabel "spiffs" is the settings partition,
     *  "logs" the drive logs' own (see simfs::logsPartition). */
    bool begin(bool formatOnFail = false, const char *basePath = "/littlefs",
               uint8_t maxOpenFiles = 10, const char *partitionLabel = "spiffs");
    void end() {}
    File open(const char *path, const char *mode = "r");
    bool exists(const char *path);
    bool remove(const char *path);
    bool rename(const char *from, const char *to);
    bool mkdir(const char *path);
    size_t totalBytes() { walk(); return _pfx.empty() ? simfs::totalBytes : simfs::logsBytes; }
    size_t usedBytes()  { walk(); return simfs::usedBytesOf(_pfx); }
private:
    std::string _pfx;                       ///< "" or "@logs": where its files sit.
    std::string key(const char *p) const { return _pfx + p; }
    void walk() const {
        simfs::walks++;
        simfs::costUs(simfs::timed ? simfs::usedBytesOf(_pfx) / 4096 * 450 : 0);
    }
};
extern LittleFSFS LittleFS;
namespace fs { using ::LittleFSFS; }
