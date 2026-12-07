idf_component_register(SRCS "wake_model.S" REQUIRES espressif__esp-sr)

# Эталонная русская модель входит в образ приложения, раздел Flash не требуется.
idf_component_get_property(petbox_esp_sr espressif__esp-sr COMPONENT_DIR)
set(petbox_model_scripts "${petbox_esp_sr}/model")
set(petbox_model_dir "${petbox_model_scripts}/wakenet_model/wn10_ru_privetesp")
set(petbox_vadnet_dir "${petbox_model_scripts}/vadnet_model/vadnet1_medium")
set(petbox_nsnet_dir "${petbox_model_scripts}/nsnet_model/nsnet2")
set(petbox_model_tool "${COMPONENT_DIR}/../../../tools/pack_wake_model.py")
set(petbox_model_bin "${CMAKE_CURRENT_BINARY_DIR}/petbox_wake_model.bin")
set(petbox_diag_model_bin "${CMAKE_CURRENT_BINARY_DIR}/petbox_diag_speech_models.bin")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${petbox_model_tool}" "${petbox_model_scripts}/movemodel.py" "${petbox_model_scripts}/pack_model.py"
    "${petbox_model_dir}/wn10_data_p1" "${petbox_model_dir}/_MODEL_INFO_p1"
    "${petbox_vadnet_dir}/_MODEL_INFO_" "${petbox_vadnet_dir}/vadn1_index" "${petbox_vadnet_dir}/vadn1_data"
    "${petbox_nsnet_dir}/_MODEL_INFO_" "${petbox_nsnet_dir}/nsnet2_index" "${petbox_nsnet_dir}/nsnet2_data")
execute_process(COMMAND "${PYTHON}" -B "${petbox_model_tool}" "${petbox_model_scripts}" "${petbox_model_bin}"
    RESULT_VARIABLE petbox_model_result)
if(NOT petbox_model_result EQUAL 0)
    message(FATAL_ERROR "PetBox: WakeNet model preparation failed")
endif()

# В диагностике WakeNet, VadNet и NSNet используют один пакет моделей ESP-SR.
execute_process(COMMAND "${PYTHON}" -B "${petbox_model_tool}" "${petbox_model_scripts}" "${petbox_diag_model_bin}" --vadnet --nsnet
    RESULT_VARIABLE petbox_model_result)
if(NOT petbox_model_result EQUAL 0)
    message(FATAL_ERROR "PetBox: diagnostic speech model preparation failed")
endif()

set_source_files_properties("wake_model.S" PROPERTIES OBJECT_DEPENDS "${petbox_model_bin};${petbox_diag_model_bin}")
# PlatformIO компилирует через SCons и отслеживает параметры компилятора отдельно от OBJECT_DEPENDS.
file(SHA256 "${petbox_model_bin}" petbox_model_hash)
file(SHA256 "${petbox_diag_model_bin}" petbox_diag_model_hash)
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    "PETBOX_WAKE_MODEL_BIN=\"${petbox_model_bin}\""
    "PETBOX_DIAG_SPEECH_MODELS_BIN=\"${petbox_diag_model_bin}\""
    "PETBOX_SPEECH_MODELS_HASH=\"${petbox_model_hash}:${petbox_diag_model_hash}\"")
