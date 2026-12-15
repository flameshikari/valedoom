// Slot order matches the emulator's ROM inputs.
export const model = {
  id: "sc55", name: "SC-55mkII", version: "1.01",
  slots: [
    {label:"Main Processor", chip:"R15199858", sha256:"8a1eb33c7599b746c0c50283e4349a1bb1773b5c0ec0e9661219bf6c067d2042"},
    {label:"Control", chip:"R00233567", sha256:"a4c9fd821059054c7e7681d61f49ce6f42ed2fe407a7ec1ba0dfdc9722582ce0"},
    {label:"Secondary Processor", chip:"R15199880", sha256:"b0b5f865a403f7308b4be8d0ed3ba2ed1c22db881b8a8326769dea222f6431d8"},
    {label:"PCM 1", chip:"R15209359", sha256:"c6429e21b9b3a02fbd68ef0b2053668433bee0bccd537a71841bc70b8874243b"},
    {label:"PCM 2", chip:"R15279813", sha256:"5b753f6cef4cfc7fcafe1430fecbb94a739b874e55356246a46abe24097ee491"},
  ],
};
