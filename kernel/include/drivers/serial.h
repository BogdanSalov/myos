/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

#ifndef SERIAL_H
#define SERIAL_H

void serial_init();
void serial_write(char *str);    // the kernel log
struct vfile;
int serial_is_tty_file(const struct vfile *f);
void serial_register();          // /dev/ttyS0 (devfs_init)
void serial_start();             // its receiving thread (pid 1)

#endif
