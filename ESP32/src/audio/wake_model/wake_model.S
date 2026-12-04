    .section .rodata.petbox_wake_model,"a",@progbits
    .balign 16
    .global PetBox_WakeModel
PetBox_WakeModel:
    .incbin PETBOX_WAKE_MODEL_BIN
