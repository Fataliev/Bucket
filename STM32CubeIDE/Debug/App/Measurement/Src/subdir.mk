################################################################################
# Automatically-generated file. Do not edit!
# Toolchain: GNU Tools for STM32 (12.3.rel1)
################################################################################

# Add inputs and outputs from these tool invocations to the build variables 
C_SRCS += \
../App/Measurement/Src/accu_logic.c \
../App/Measurement/Src/measure_fsm.c \
../App/Measurement/Src/rtd_temp.c \
../App/Measurement/Src/status.c \
../App/Measurement/Src/weight_filter.c \
../App/Measurement/Src/weight_math.c 

OBJS += \
./App/Measurement/Src/accu_logic.o \
./App/Measurement/Src/measure_fsm.o \
./App/Measurement/Src/rtd_temp.o \
./App/Measurement/Src/status.o \
./App/Measurement/Src/weight_filter.o \
./App/Measurement/Src/weight_math.o 

C_DEPS += \
./App/Measurement/Src/accu_logic.d \
./App/Measurement/Src/measure_fsm.d \
./App/Measurement/Src/rtd_temp.d \
./App/Measurement/Src/status.d \
./App/Measurement/Src/weight_filter.d \
./App/Measurement/Src/weight_math.d 


# Each subdirectory must supply rules for building sources it contributes
App/Measurement/Src/%.o App/Measurement/Src/%.su App/Measurement/Src/%.cyclo: ../App/Measurement/Src/%.c App/Measurement/Src/subdir.mk
	arm-none-eabi-gcc "$<" -mcpu=cortex-m3 -std=gnu11 -g3 -DDEBUG -DUSE_FULL_LL_DRIVER -DSTM32F103xB -DHSE_VALUE=8000000 -DHSE_STARTUP_TIMEOUT=100 -DLSE_STARTUP_TIMEOUT=5000 -DLSE_VALUE=32768 -DHSI_VALUE=8000000 -DLSI_VALUE=40000 -DVDD_VALUE=3300 -DPREFETCH_ENABLE=1 -c -I../../Core/Inc -I"../../STM32CubeIDE/Platform/Inc" -I"../../STM32CubeIDE/App/Measurement/Inc" -I"../../STM32CubeIDE/App/Protocols/Inc" -I"../../STM32CubeIDE/App/System/Inc" -I../../Drivers/STM32F1xx_HAL_Driver/Inc -I../../Drivers/CMSIS/Device/ST/STM32F1xx/Include -I../../Drivers/CMSIS/Include -I"../../STM32CubeIDE/Drivers/Inc" -Os -ffunction-sections -fdata-sections -Wall -fstack-usage -fcyclomatic-complexity -MMD -MP -MF"$(@:%.o=%.d)" -MT"$@" --specs=nano.specs -mfloat-abi=soft -mthumb -o "$@"

clean: clean-App-2f-Measurement-2f-Src

clean-App-2f-Measurement-2f-Src:
	-$(RM) ./App/Measurement/Src/accu_logic.cyclo ./App/Measurement/Src/accu_logic.d ./App/Measurement/Src/accu_logic.o ./App/Measurement/Src/accu_logic.su ./App/Measurement/Src/measure_fsm.cyclo ./App/Measurement/Src/measure_fsm.d ./App/Measurement/Src/measure_fsm.o ./App/Measurement/Src/measure_fsm.su ./App/Measurement/Src/rtd_temp.cyclo ./App/Measurement/Src/rtd_temp.d ./App/Measurement/Src/rtd_temp.o ./App/Measurement/Src/rtd_temp.su ./App/Measurement/Src/status.cyclo ./App/Measurement/Src/status.d ./App/Measurement/Src/status.o ./App/Measurement/Src/status.su ./App/Measurement/Src/weight_filter.cyclo ./App/Measurement/Src/weight_filter.d ./App/Measurement/Src/weight_filter.o ./App/Measurement/Src/weight_filter.su ./App/Measurement/Src/weight_math.cyclo ./App/Measurement/Src/weight_math.d ./App/Measurement/Src/weight_math.o ./App/Measurement/Src/weight_math.su

.PHONY: clean-App-2f-Measurement-2f-Src

