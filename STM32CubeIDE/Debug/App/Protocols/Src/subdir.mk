################################################################################
# Automatically-generated file. Do not edit!
# Toolchain: GNU Tools for STM32 (12.3.rel1)
################################################################################

# Add inputs and outputs from these tool invocations to the build variables 
C_SRCS += \
../App/Protocols/Src/cmd_usb.c \
../App/Protocols/Src/proto_ascii.c \
../App/Protocols/Src/proto_iface.c \
../App/Protocols/Src/proto_parser.c \
../App/Protocols/Src/proto_sdi12.c 

OBJS += \
./App/Protocols/Src/cmd_usb.o \
./App/Protocols/Src/proto_ascii.o \
./App/Protocols/Src/proto_iface.o \
./App/Protocols/Src/proto_parser.o \
./App/Protocols/Src/proto_sdi12.o 

C_DEPS += \
./App/Protocols/Src/cmd_usb.d \
./App/Protocols/Src/proto_ascii.d \
./App/Protocols/Src/proto_iface.d \
./App/Protocols/Src/proto_parser.d \
./App/Protocols/Src/proto_sdi12.d 


# Each subdirectory must supply rules for building sources it contributes
App/Protocols/Src/%.o App/Protocols/Src/%.su App/Protocols/Src/%.cyclo: ../App/Protocols/Src/%.c App/Protocols/Src/subdir.mk
	arm-none-eabi-gcc "$<" -mcpu=cortex-m3 -std=gnu11 -g3 -DDEBUG -DUSE_FULL_LL_DRIVER -DSTM32F103xB -DHSE_VALUE=8000000 -DHSE_STARTUP_TIMEOUT=100 -DLSE_STARTUP_TIMEOUT=5000 -DLSE_VALUE=32768 -DHSI_VALUE=8000000 -DLSI_VALUE=40000 -DVDD_VALUE=3300 -DPREFETCH_ENABLE=1 -c -I../../Core/Inc -I"../../STM32CubeIDE/Platform/Inc" -I"../../STM32CubeIDE/App/Measurement/Inc" -I"../../STM32CubeIDE/App/Protocols/Inc" -I"../../STM32CubeIDE/App/System/Inc" -I../../Drivers/STM32F1xx_HAL_Driver/Inc -I../../Drivers/CMSIS/Device/ST/STM32F1xx/Include -I../../Drivers/CMSIS/Include -I"../../STM32CubeIDE/Drivers/Inc" -Os -ffunction-sections -fdata-sections -Wall -fstack-usage -fcyclomatic-complexity -MMD -MP -MF"$(@:%.o=%.d)" -MT"$@" --specs=nano.specs -mfloat-abi=soft -mthumb -o "$@"

clean: clean-App-2f-Protocols-2f-Src

clean-App-2f-Protocols-2f-Src:
	-$(RM) ./App/Protocols/Src/cmd_usb.cyclo ./App/Protocols/Src/cmd_usb.d ./App/Protocols/Src/cmd_usb.o ./App/Protocols/Src/cmd_usb.su ./App/Protocols/Src/proto_ascii.cyclo ./App/Protocols/Src/proto_ascii.d ./App/Protocols/Src/proto_ascii.o ./App/Protocols/Src/proto_ascii.su ./App/Protocols/Src/proto_iface.cyclo ./App/Protocols/Src/proto_iface.d ./App/Protocols/Src/proto_iface.o ./App/Protocols/Src/proto_iface.su ./App/Protocols/Src/proto_parser.cyclo ./App/Protocols/Src/proto_parser.d ./App/Protocols/Src/proto_parser.o ./App/Protocols/Src/proto_parser.su ./App/Protocols/Src/proto_sdi12.cyclo ./App/Protocols/Src/proto_sdi12.d ./App/Protocols/Src/proto_sdi12.o ./App/Protocols/Src/proto_sdi12.su

.PHONY: clean-App-2f-Protocols-2f-Src

