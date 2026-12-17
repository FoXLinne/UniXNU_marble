// The generated 24B119 header declares slots 168 and up. Forward inherited
// IOService slots overridden by AppleUSBXDCI and IOUSBDeviceController through
// their own vtable, including the init that allocates the controller work loop.
bool init(OSDictionary *properties = nullptr) override { return AppleUSBXDCI::init(properties); }
void free() override { AppleUSBXDCI::free(); }
IOReturn setProperties(OSObject *properties) override { return AppleUSBXDCI::setProperties(properties); }
void stop(IOService *service) override { AppleUSBXDCI::stop(service); }
bool terminate(IOOptionBits options = 0) override { return AppleUSBXDCI::terminate(options); }
IOWorkLoop *getWorkLoop() const override { return AppleUSBXDCI::getWorkLoop(); }
IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *a, void *b, void *c, void *d) override {
    return AppleUSBXDCI::callPlatformFunction(name, wait, a, b, c, d);
}
IOReturn setPowerState(unsigned long state, IOService *service) override {
    return AppleUSBXDCI::setPowerState(state, service);
}
unsigned long maxCapabilityForDomainState(IOPMPowerFlags flags) override {
    return AppleUSBXDCI::maxCapabilityForDomainState(flags);
}
unsigned long initialPowerStateForDomainState(IOPMPowerFlags flags) override {
    return AppleUSBXDCI::initialPowerStateForDomainState(flags);
}
IOReturn powerStateWillChangeTo(IOPMPowerFlags flags, unsigned long state, IOService *service) override {
    return AppleUSBXDCI::powerStateWillChangeTo(flags, state, service);
}
IOReturn powerStateDidChangeTo(IOPMPowerFlags flags, unsigned long state, IOService *service) override {
    return AppleUSBXDCI::powerStateDidChangeTo(flags, state, service);
}
