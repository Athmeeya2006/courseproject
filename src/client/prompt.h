#ifndef PROMPT_H
#define PROMPT_H

bool prompt_run(int fd, const struct config *cfg);
void output_print(const uint8_t *data, size_t len);
void output_newline(void);

#endif
