# Questions of the glue writer (hardware facts it did not look for)

1. Does clearing the PCI Bus Master Enable bit of the integrated graphics device stop **all** memory access of the render engine, and
   what does it do to the display engine that shows the screen? If it stops the engine and leaves the screen (or if losing the screen
   is acceptable), the kext could clear it when the core is lost, which would make CLIENT-WISHES 1 unnecessary.
2. With VT-d translating the device: is there anything about the device's translation besides the system's IOMapper that the kext must
   know? (The kext publishes no service then, because the client hands over physical addresses.)
