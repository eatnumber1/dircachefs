// The main of flags_outside_main_paths/dcfs/header_main.cc, in a header: the
// translation unit defines main, but not in its main file.
int main(int argc, char **argv) { return argc + (argv == nullptr); }
