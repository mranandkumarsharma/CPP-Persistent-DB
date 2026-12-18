#include "CommandHandler.hpp"

int main(int argc, char* argv[]) {
    CommandHandler handler;
    return handler.execute(argc, argv);
}
