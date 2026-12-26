    .section .rodata.epniccc_scene, "a"
    .balign 4
    .global epniccc_scene1_bin
    .global epniccc_scene1_bin_end
epniccc_scene1_bin:
    .incbin "third_party/epass-applications/applications/epniccc/scene1.bin"
epniccc_scene1_bin_end:
