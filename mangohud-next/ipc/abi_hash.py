import ast
import hashlib
from pathlib import Path
import re
import sys


ABI_ARGS = {
    'sd_bus_message_new_signal': (4,),
    'sd_bus_message_new_method_call': (5,),
    'sd_bus_message_append': (1,),
    'sd_bus_message_appendv': (1,),
    'sd_bus_message_read': (1,),
    'sd_bus_message_readv': (1,),
    'sd_bus_message_open_container': (1, 2),
    'sd_bus_message_enter_container': (1, 2),
    'sd_bus_message_append_array': (1,),
    'sd_bus_message_read_array': (1,),
    'sd_bus_reply_method_return': (1,),
    'sd_bus_reply_method_returnv': (1,),
    'sd_bus_emit_signal': (3, 4),
    'sd_bus_emit_signalv': (3, 4),
    'sd_bus_call_method': (4, 7),
    'sd_bus_call_methodv': (4, 7),
    'sd_bus_call_method_async': (5, 8),
    'sd_bus_call_method_asyncv': (5, 8),
    'SD_BUS_METHOD': (0, 1, 2),
    'SD_BUS_METHOD_WITH_OFFSET': (0, 1, 2),
    'SD_BUS_SIGNAL': (0, 1),
    'SD_BUS_PROPERTY': (0, 1),
    'SD_BUS_WRITABLE_PROPERTY': (0, 1),
}

TOKEN = re.compile(
    r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|'
    r"(?<!\w)'(?:\\.|[^'\\])*'|[A-Za-z_]\w*|[^\s]",
    re.DOTALL,
)


def abi_fields(source):
    tokens = [m.group() for m in TOKEN.finditer(source)
              if not m.group().startswith(('//', '/*'))]
    for i, name in enumerate(tokens):
        if name not in ABI_ARGS or tokens[i + 1:i + 2] != ['(']:
            continue
        indices = ABI_ARGS[name]
        argument = []
        depth = 0
        index = 0
        for token in tokens[i + 2:]:
            if depth == 0 and token in (',', ')'):
                if index in indices:
                    if not argument or any(part[0] not in ('"', "'") for part in argument):
                        raise ValueError(f'{name}: argument {index + 1} must be a literal')
                    yield ''.join(ast.literal_eval(part) for part in argument)
                if index == max(indices):
                    break
                if token == ')':
                    raise ValueError(f'{name}: missing ABI argument')
                argument = []
                index += 1
                continue
            if token in ('(', '[', '{'):
                depth += 1
            elif token in (')', ']', '}'):
                depth -= 1
            argument.append(token)
        else:
            raise ValueError(f'{name}: unterminated call')


def main():
    output, *inputs = sys.argv[1:]
    values = [value for filename in inputs
              for value in abi_fields(Path(filename).read_text())]
    if not values:
        raise ValueError('No D-Bus ABI fields found')
    checksum = hashlib.sha256('\0'.join(values).encode()).hexdigest()[:16]
    Path(output).write_text(
        f'#pragma once\n\n#define MANGOHUD_IPC_ABI_HASH 0x{checksum}ULL\n')


if __name__ == '__main__':
    main()
