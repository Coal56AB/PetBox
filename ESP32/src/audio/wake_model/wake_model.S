    .section .rodata.petbox_wake_model,"a",@progbits
    .balign 16
    .global PetBox_WakeModel
PetBox_WakeModel:
#ifdef PETBOX_AUDIO_DIAG
    .incbin PETBOX_DIAG_SPEECH_MODELS_BIN
#else
    .incbin PETBOX_WAKE_MODEL_BIN
#endif
