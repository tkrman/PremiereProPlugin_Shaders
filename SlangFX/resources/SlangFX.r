#include "AEConfig.h"
#include "AE_General.r"

resource 'PiPL' (16000) {
    {
        Kind { AEEffect },
        Name { "SlangFX" },
        Category { "SlangFX" },
        CodeWin64X86 { "EntryPointFunc" },
        AE_PiPL_Version { 2, 0 },
        AE_Effect_Spec_Version { 13, 14 },
        AE_Effect_Version { 524288 },
        AE_Effect_Info_Flags { 0 },
        AE_Effect_Global_OutFlags { 0x40 },
        AE_Effect_Global_OutFlags_2 { 0x100 },
        AE_Effect_Match_Name { "SlangFX" },
        AE_Reserved_Info { 8 }
    }
};