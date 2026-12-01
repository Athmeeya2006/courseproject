#ifndef COMMANDS_H
#define COMMANDS_H

bool command_run(int fd, char *line, uint32_t *sent_type);
void command_reply(uint32_t sent_type, uint32_t status, const uint8_t *text, size_t len);
int command_follow_job(void);

#endif
