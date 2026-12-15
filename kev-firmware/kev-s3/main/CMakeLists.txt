idf_component_register(SRCS "main.c"
                            "motor.c"
                            "head_diff.c"
                            "wheel_diff.c"
                            "motion.c"
                            "s3_link.c"
                    INCLUDE_DIRS "."
                    REQUIRES esp_driver_gpio esp_driver_ledc esp_driver_pcnt
                             esp_driver_uart esp_timer s3_proto)
