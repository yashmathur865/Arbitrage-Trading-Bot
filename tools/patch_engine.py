#!/usr/bin/env python3
# Patches Engine.cpp: restores the correct printSummary and adds TLS-safe snapshot reads.

src = '/mnt/c/ArbitrageTradingBot/engine/core/src/Engine.cpp'

with open(src, 'r') as f:
    content = f.read()

start = content.find('void Engine::printSummary()')
end   = content.find('}\n\n// -----------', start) + 2

# Build the correct C++ function as a byte-perfect Python string.
NL  = '\n'          # newline
BSN = '\\' + 'n'   # literal \n for C++ format strings
DQ  = '"'           # double-quote

lines = [
    f'void Engine::printSummary() const noexcept{NL}',
    f'{{{NL}',
    f'    std::puts("{DQ}\\n===== Engine Summary ====={DQ});{NL}'.replace('"\\n===', '"' + BSN + '==='),
    f'{NL}',
    f'    if (ioThread_){NL}',
    f'    {{{NL}',
    f'        std::printf("{DQ}  Frames received:  %llu\\n{DQ}",{NL}'.replace('"  Frames', '"  Frames').replace('\\n"', BSN + '"'),
    f'                    static_cast<unsigned long long>(ioThread_->totalFramesReceived()));{NL}',
    f'        std::printf("{DQ}  Gaps detected:    %llu\\n{DQ}",{NL}'.replace('"  Gaps', '"  Gaps').replace('\\n"', BSN + '"'),
    f'                    static_cast<unsigned long long>(ioThread_->totalGapsDetected()));{NL}',
    f'        std::printf("{DQ}  Reconnects:       %llu\\n{DQ}",{NL}'.replace('"  Recon', '"  Recon').replace('\\n"', BSN + '"'),
    f'                    static_cast<unsigned long long>(ioThread_->totalReconnects()));{NL}',
    f'        std::printf("{DQ}  Ring drops:       %llu\\n{DQ}",{NL}'.replace('"  Ring', '"  Ring').replace('\\n"', BSN + '"'),
    f'                    static_cast<unsigned long long>(ioThread_->totalDroppedFrames()));{NL}',
    f'{NL}',
    f'        receiveToRingSnapshot_.p50Nanoseconds  = ioThread_->finalReceiveP50Ns_;{NL}',
    f'        receiveToRingSnapshot_.p99Nanoseconds  = ioThread_->finalReceiveP99Ns_;{NL}',
    f'        receiveToRingSnapshot_.p999Nanoseconds = ioThread_->finalReceiveP999Ns_;{NL}',
    f'        parseSnapshot_.p50Nanoseconds          = ioThread_->finalParseP50Ns_;{NL}',
    f'        parseSnapshot_.p99Nanoseconds          = ioThread_->finalParseP99Ns_;{NL}',
    f'        parseSnapshot_.p999Nanoseconds         = ioThread_->finalParseP99Ns_;{NL}',
    f'    }}{NL}',
    f'{NL}',
    f'    if (hotThread_){NL}',
    f'    {{{NL}',
    f'        std::printf("{DQ}  Updates consumed: %llu\\n{DQ}",{NL}'.replace('\\n"', BSN + '"'),
    f'                    static_cast<unsigned long long>(hotThread_->totalUpdatesProcessed()));{NL}',
    f'{NL}',
    f'        ioToHotSnapshot_.p50Nanoseconds  = hotThread_->finalDeliveryP50Ns_;{NL}',
    f'        ioToHotSnapshot_.p99Nanoseconds  = hotThread_->finalDeliveryP99Ns_;{NL}',
    f'        ioToHotSnapshot_.p999Nanoseconds = hotThread_->finalDeliveryP999Ns_;{NL}',
    f'{NL}',
]

# These need exact format string content
p50_line  = '        std::printf("  I/O->hot latency:' + BSN + 'n");\n'
p99_line  = '        std::printf("    p50:   %6lld ns' + BSN + 'n",  static_cast<long long>(ioToHotSnapshot_.p50Nanoseconds));\n'
p999_line = '        std::printf("    p99:   %6lld ns' + BSN + 'n",  static_cast<long long>(ioToHotSnapshot_.p99Nanoseconds));\n'
p9999_line= '        std::printf("    p99.9: %6lld ns' + BSN + 'n",  static_cast<long long>(ioToHotSnapshot_.p999Nanoseconds));\n'

lines += [p50_line, p99_line, p999_line, p9999_line]
lines += [
    f'    }}{NL}',
    f'{NL}',
    '    std::puts("==========================");\n',
    '}\n',
]

# This approach with f-strings is also getting mangled. Let's just write it directly.
correct = (
    'void Engine::printSummary() const noexcept\n'
    '{\n'
    '    std::puts("\\n===== Engine Summary =====");\n'
    '\n'
    '    if (ioThread_)\n'
    '    {\n'
    '        std::printf("  Frames received:  %llu\\n",\n'
    '                    static_cast<unsigned long long>(ioThread_->totalFramesReceived()));\n'
    '        std::printf("  Gaps detected:    %llu\\n",\n'
    '                    static_cast<unsigned long long>(ioThread_->totalGapsDetected()));\n'
    '        std::printf("  Reconnects:       %llu\\n",\n'
    '                    static_cast<unsigned long long>(ioThread_->totalReconnects()));\n'
    '        std::printf("  Ring drops:       %llu\\n",\n'
    '                    static_cast<unsigned long long>(ioThread_->totalDroppedFrames()));\n'
    '\n'
    '        receiveToRingSnapshot_.p50Nanoseconds  = ioThread_->finalReceiveP50Ns_;\n'
    '        receiveToRingSnapshot_.p99Nanoseconds  = ioThread_->finalReceiveP99Ns_;\n'
    '        receiveToRingSnapshot_.p999Nanoseconds = ioThread_->finalReceiveP999Ns_;\n'
    '        parseSnapshot_.p50Nanoseconds          = ioThread_->finalParseP50Ns_;\n'
    '        parseSnapshot_.p99Nanoseconds          = ioThread_->finalParseP99Ns_;\n'
    '        parseSnapshot_.p999Nanoseconds         = ioThread_->finalParseP99Ns_;\n'
    '    }\n'
    '\n'
    '    if (hotThread_)\n'
    '    {\n'
    '        std::printf("  Updates consumed: %llu\\n",\n'
    '                    static_cast<unsigned long long>(hotThread_->totalUpdatesProcessed()));\n'
    '\n'
    '        ioToHotSnapshot_.p50Nanoseconds  = hotThread_->finalDeliveryP50Ns_;\n'
    '        ioToHotSnapshot_.p99Nanoseconds  = hotThread_->finalDeliveryP99Ns_;\n'
    '        ioToHotSnapshot_.p999Nanoseconds = hotThread_->finalDeliveryP999Ns_;\n'
    '\n'
    '        std::printf("  I/O->hot latency:\\n");\n'
    '        std::printf("    p50:   %6lld ns\\n",  static_cast<long long>(ioToHotSnapshot_.p50Nanoseconds));\n'
    '        std::printf("    p99:   %6lld ns\\n",  static_cast<long long>(ioToHotSnapshot_.p99Nanoseconds));\n'
    '        std::printf("    p99.9: %6lld ns\\n",  static_cast<long long>(ioToHotSnapshot_.p999Nanoseconds));\n'
    '    }\n'
    '\n'
    '    std::puts("==========================");\n'
    '}\n'
)

content = content[:start] + correct + content[end:]
with open(src, 'w') as f:
    f.write(content)

# Verify
with open(src, 'r') as f:
    lines_out = f.readlines()
for i in range(135, 145):
    print(f'{i+1}: {repr(lines_out[i].rstrip())}')
print('Patch complete.')
