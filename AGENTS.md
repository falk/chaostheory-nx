# Emulator runs

Always use the NVIDIA GPU for emulator runs. Do not use lavapipe/llvmpipe or
Intel graphics. Set `VK_DRIVER_FILES=/usr/share/vulkan/icd.d/nvidia_icd.json`
and verify the emulator's GPU initialization log names the NVIDIA device.
Use `switch/ryubing.sh`, which enforces NVIDIA Vulkan. If NVIDIA is unavailable,
report the problem instead of silently falling back to software rendering.
