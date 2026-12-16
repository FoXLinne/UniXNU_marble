"""Shared board and Adreno translation units for both XNU release targets."""


def gpu_sources(package, drivers, kits, accelerator):
    driver = drivers / 'Adreno740'
    sources = [package / name for name in
               ('MarbleGpu.cpp', 'MarbleGmu.cpp', 'MarbleAdreno.cpp', 'MarbleZap.cpp')]
    sources += [driver / ('NativeAdreno' + name + '.cpp') for name in
                ('Memory', 'Pool', 'Cpu', 'SmmuMemory', 'SmmuContext', 'Vm', 'GpuContext', 'Ring', 'CpInit',
                 'Pwrup', 'Preempt', 'Submit', 'UserClient', 'Publish', 'Timer', 'KernelTime')]
    sources += sorted((kits / 'ArmSmmu4K').glob('ArmSmmu4K*.c'))
    sources += [kits / 'AdrenoPM4/AdrenoPM4.c']
    sources += [kits / 'AdrenoFirmware' / name for name in
                ('AdrenoFirmware.c', 'AdrenoHfi.c', 'AdrenoHfiVotes.c')]
    sources += [drivers / 'GopFramebuffer/NativeGOPPresenter.cpp', accelerator]
    return sources
