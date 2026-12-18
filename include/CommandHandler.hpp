#pragma once

class CommandHandler {
public:
    // Returns the process exit code: 0 success, 1 failure, 2 usage error.
    int execute(int argc, char** argv);
};
