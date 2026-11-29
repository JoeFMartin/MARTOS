#include "image.h"
#include "arch.h"

// The two ELF structures the core reads, as the ELF-64 format lays them out.
struct header {
    uint8_t magic[4];
    uint8_t width; // 2 means 64-bit
    uint8_t rest[11];
    uint16_t type;
    uint16_t machine;
    uint32_t version;
    uint64_t entry;
    uint64_t programs_at;
    uint64_t sections_at;
    uint32_t flags;
    uint16_t header_bytes;
    uint16_t program_bytes;
    uint16_t program_count;
    uint16_t section_bytes;
    uint16_t section_count;
    uint16_t names_section;
};

struct program {
    uint32_t type;  // 1 means it is to be loaded
    uint32_t flags; // 1 execute, 2 write
    uint64_t at;
    uint64_t address;
    uint64_t physical;
    uint64_t file_bytes;
    uint64_t memory_bytes;
    uint64_t alignment;
};

// Copies part of the image into the core's own memory.
static bool read(struct span image, uint64_t at, void *to, uint64_t bytes) {
    return at <= image.length && bytes <= image.length - at &&
           space_copy(0, (uint64_t)to, (struct span){image.space, image.address + at, bytes});
}

bool image_load(uint64_t space, struct span image, uint64_t *entry) {
    struct header header;
    if (!read(image, 0, &header, sizeof header) ||
        !text_same((struct text){header.magic, 4}, TEXT("\177ELF")) || header.width != 2 ||
        header.machine != image_machine) {
        return false;
    }
    for (uint64_t index = 0; index < header.program_count; index++) {
        struct program program;
        if (!read(image, header.programs_at + index * header.program_bytes, &program,
                  sizeof program)) {
            return false;
        }
        if (program.type != 1) {
            continue;
        }
        unsigned access =
            (program.flags & 2 ? access_write : 0) | (program.flags & 1 ? access_execute : 0);
        struct span bytes = {image.space, image.address + program.at, program.file_bytes};
        if (program.file_bytes > program.memory_bytes || program.at > image.length ||
            program.file_bytes > image.length - program.at || program.memory_bytes > module_limit ||
            !space_fill(space, program.address, program.memory_bytes, access) ||
            !space_copy(space, program.address, bytes)) {
            return false;
        }
    }
    *entry = header.entry;
    return true;
}
