    struct RegistrationInfo {
        uint32_t version, size;             // 0x000
        uint32_t family;                    // 0x008
        uint32_t subFamily;                 // 0x00c
        uint32_t role;                      // 0x010
        uint32_t flags;                     // 0x014
        uint8_t  pad18[12];
        uint32_t txPacketTap;               // 0x024
        uint32_t rxPacketTap;               // 0x028
        uint32_t pad2c;
        const char *namePrefix;             // 0x030
        uint32_t unit;                      // 0x038
        uint16_t txHeadroom;                // 0x03c
        uint16_t pad3e;
        uint32_t options;                   // 0x040
        uint32_t minPacketSize;             // 0x044
        uint32_t txMaxTransfer;             // 0x048
        uint32_t rxMaxTransfer;             // 0x04c
        uint8_t  pad50[0xb8];
        uint8_t  mac[6];                    // 0x108
        uint8_t  pad10e[0x22];
    };
    static_assert(sizeof(RegistrationInfo) == 0x130, "RegistrationInfo");
    bool initRegistrationInfo(RegistrationInfo *, unsigned int version, unsigned long size);
