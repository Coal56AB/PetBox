idf_component_register(SRCS "wake_model.S" REQUIRES espressif__esp-sr)

# Эталонная русская модель входит в образ приложения, раздел Flash не требуется.
idf_component_get_property(petbox_esp_sr espressif__esp-sr COMPONENT_DIR)
set(petbox_model_scripts "${petbox_esp_sr}/model")
set(petbox_model_dir "${petbox_model_scripts}/wakenet_model/wn10_ru_privetesp")
set(petbox_model_tool "${COMPONENT_DIR}/../../../tools/pack_wake_model.py")
set(petbox_model_bin "${CMAKE_CURRENT_BINARY_DIR}/petbox_wake_model.bin")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${petbox_model_tool}" "${petbox_model_scripts}/movemodel.py" "${petbox_model_scripts}/pack_model.py"
    "${petbox_model_dir}/wn10_data_p1" "${petbox_model_dir}/_MODEL_INFO_p1")
execute_process(COMMAND "${PYTHON}" -B "${petbox_model_tool}" "${petbox_model_scripts}" "${petbox_model_bin}"
    RESULT_VARIABLE petbox_model_result)
if(NOT petbox_model_result EQUAL 0)
    message(FATAL_ERROR "PetBox: WakeNet model preparation failed")
endif()
set_source_files_properties("wake_model.S" PROPERTIES OBJECT_DEPENDS "${petbox_model_bin}")
target_compile_definitions(${COMPONENT_LIB} PRIVATE "PETBOX_WAKE_MODEL_BIN=\"${petbox_model_bin}\"")
