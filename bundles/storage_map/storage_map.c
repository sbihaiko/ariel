/* Copyright (C) 2026 Sandro Bihaiko

This program is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 3, or (at your option) any
later version.

This program is distributed in the hope that it will be useful, but
WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, see <http://www.gnu.org/licenses/>.  */

/*
 * storage_map: keep app config paths matched to the drive nicknames in
 * /data/storages.map.
 *
 * The console mounts removable volumes as /mnt/usb0..usb7 in an order that
 * changes between boots. It answers EOPNOTSUPP to symlinkat() and ENOSYS to
 * readlinkat(), so a volume cannot get a stable path of its own. Instead the
 * map file names each drive by its size, and this payload runs at boot:
 *
 *   # /data/storages.map
 *   HD-1TB    1000  /mnt/usb3
 *   HD-500G   500   /mnt/usb0
 *   HD-240G   240   /mnt/usb2
 *   USB-128G  128   /mnt/usb1
 *
 * Each line is <nickname> <size_gb> <last_dev>. The third column is the
 * mount the drive had on the last run. On boot the payload reads the volume
 * sizes, matches each line to its current mount (within 2%), and considers
 * the old mount to have moved to the new one. It then rewrites the
 * /mnt/usb<n> tokens of every config file in one pass, using the old token
 * to choose the new mount, so two drives that trade mounts do not collide.
 * The third column is updated in place, and every other byte of the map and
 * of the config files is kept. Configs rewritten:
 *
 *   RetroArch/ES-DE  config/retroarch.cfg, es_settings.xml, es_systems.xml,
 *                    playlists (lpl files)
 *   Eden             /data/prosperoeden/config/prosperoeden.json
 *   EglantinePS5     /data/eglantineps5/config/eglantineps5.json
 *
 * Every run appends lines to /data/storage-map.log.
 */

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifndef ARIEL_HOST_BUILD
#include <sys/mount.h>
#endif
#include <unistd.h>

#define USB_COUNT  8
#define PATH_LEN   1024
#define MAP_LEN    65536
#define NAME_LEN   64
#define SIZE_LEN   32
#define MAX_ENTRIES 32
#define TOLERANCE  0.02
#define APP_NAME   "PPSA99169"

/* Empty on the console; the host build points it at a fake tree. */
static const char *root = "";

struct entry {
  char name[NAME_LEN];
  char size_text[SIZE_LEN];
  double size_gb;
  int last_idx;
  int new_idx;
  int matched;
  int changed;
  size_t line_start;
  size_t line_end;
  int dev_pos;
};


static void
init_root(void) {
#ifdef ARIEL_HOST_BUILD
  const char *r = getenv("STORAGE_MAP_ROOT");
  if(r != NULL) {
    root = r;
  }
#endif
}


static void
under_root(char *out, size_t out_len, const char *console_path) {
  snprintf(out, out_len, "%s%s", root, console_path);
}


static int
is_dir(const char *path) {
  struct stat st;

  return !stat(path, &st) && S_ISDIR(st.st_mode);
}


static const char *
shown(const char *path) {
  size_t n = strlen(root);

  return n && !strncmp(path, root, n) ? path + n : path;
}


/*
 * Total size of the mounted volume at /mnt/usb<idx>, in decimal GB, or 0
 * when no exFAT volume is mounted there. On the host build the sizes come
 * from STORAGE_MAP_SIZES, "0=500.09,1=127.83,2=240.05,3=1000.17".
 */
static double
volume_size_gb(int idx) {
#ifdef ARIEL_HOST_BUILD
  static int parsed;
  static int present[USB_COUNT];
  static double sizes[USB_COUNT];

  if(!parsed) {
    const char *spec = getenv("STORAGE_MAP_SIZES");
    char copy[512];

    parsed = 1;
    if(spec == NULL || strlen(spec) >= sizeof(copy)) {
      return 0;
    }
    snprintf(copy, sizeof(copy), "%s", spec);
    {
      char *save = NULL;
      char *part;

      for(part=strtok_r(copy, ",", &save); part; part=strtok_r(NULL, ",", &save)) {
        int i;
        double gb;

        if(sscanf(part, "%d=%lf", &i, &gb) == 2 && i >= 0 && i < USB_COUNT) {
          present[i] = 1;
          sizes[i] = gb;
        }
      }
    }
  }
  return present[idx] ? sizes[idx] : 0;
#else
  char path[PATH_LEN];
  struct statfs sf;

  snprintf(path, sizeof(path), "%s/mnt/usb%d", root, idx);
  if(statfs(path, &sf) || strncmp(sf.f_fstypename, "exfatfs", sizeof(sf.f_fstypename))) {
    return 0;
  }
  if(sf.f_blocks == 0) {
    return 0;
  }
  return (double)sf.f_blocks * (double)sf.f_bsize / 1e9;
#endif
}


static char *
read_file(const char *path, long *len) {
  char *buf;
  FILE *file;
  long size;

  if((file=fopen(path, "rb")) == NULL) {
    return NULL;
  }
  if(fseek(file, 0, SEEK_END) || (size=ftell(file)) < 0 || fseek(file, 0, SEEK_SET)) {
    fclose(file);
    return NULL;
  }
  if((buf=malloc((size_t)size + 1)) == NULL) {
    fclose(file);
    return NULL;
  }
  if(fread(buf, 1, (size_t)size, file) != (size_t)size) {
    free(buf);
    fclose(file);
    return NULL;
  }
  fclose(file);
  buf[size] = '\0';
  *len = size;
  return buf;
}


/*
 * Write bytes to path through a temp file and rename, keeping the mode of
 * the file it replaces.
 */
static int
write_file(const char *path, const char *data, size_t len) {
  char temp[PATH_LEN + 32];
  struct stat st;
  FILE *file;

  if(snprintf(temp, sizeof(temp), "%s.storage-map-tmp", path) >= (int)sizeof(temp)) {
    return -1;
  }
  if((file=fopen(temp, "wb")) == NULL) {
    return -1;
  }
  if(fwrite(data, 1, len, file) != len || fclose(file)) {
    unlink(temp);
    return -1;
  }
  if(!stat(path, &st)) {
    chmod(temp, st.st_mode & 07777);
  }
  if(rename(temp, path)) {
    unlink(temp);
    return -1;
  }
  return 0;
}


/*
 * Read one line of the map at `at` into entries. Returns the offset of the
 * next line, or 0 at the end. Blank and comment lines return their end with
 * no entry added.
 */
static size_t
parse_line(const char *text, size_t len, size_t at, struct entry *entries,
           int *count, int *malformed) {
  size_t end = at;
  size_t line_len;
  char line[PATH_LEN];
  char name[NAME_LEN];
  char size_text[SIZE_LEN];
  char dev[SIZE_LEN];
  int consumed = 0;
  int n;

  while(end < len && text[end] != '\n') {
    end++;
  }
  line_len = end - at;
  if(line_len >= sizeof(line)) {
    *malformed = 1;
    return end < len ? end + 1 : end;
  }
  memcpy(line, text + at, line_len);
  line[line_len] = '\0';

  {
    char *p = line;
    while(*p == ' ' || *p == '\t') {
      p++;
    }
    if(*p == '\0' || *p == '#') {
      return end < len ? end + 1 : end;
    }
  }
  if(*count >= MAX_ENTRIES) {
    *malformed = 1;
    return end < len ? end + 1 : end;
  }
  n = sscanf(line, "%63s %31s %31s%n", name, size_text, dev, &consumed);
  if(n < 2) {
    *malformed = 1;
    return end < len ? end + 1 : end;
  }
  {
    struct entry *e = &entries[*count];
    char *stop = NULL;
    double gb = strtod(size_text, &stop);

    if(stop == size_text || *stop != '\0' || gb <= 0) {
      *malformed = 1;
      return end < len ? end + 1 : end;
    }
    memset(e, 0, sizeof(*e));
    snprintf(e->name, sizeof(e->name), "%s", name);
    snprintf(e->size_text, sizeof(e->size_text), "%s", size_text);
    e->size_gb = gb;
    e->last_idx = -1;
    e->new_idx = -1;
    e->dev_pos = -1;
    e->line_start = at;
    e->line_end = end < len ? end + 1 : end;
    if(n >= 3 && strlen(dev) == 9 && !strncmp(dev, "/mnt/usb", 8) &&
       dev[8] >= '0' && dev[8] <= '7') {
      int dev_offset = consumed - (int)strlen(dev);

      e->last_idx = dev[8] - '0';
      e->dev_pos = (int)at + dev_offset + 8;
    }
    (*count)++;
  }
  return end < len ? end + 1 : end;
}


/*
 * Match each entry to a volume by its total size. Two entries that would
 * take the same mount are left unmatched and reported, because a wrong
 * match would rewrite config paths to the wrong drive.
 */
static void
resolve_entries(struct entry *entries, int count) {
  int i, j;

  for(i=0; i<count; i++) {
    double best_diff = 0;
    int best = -1;

    for(j=0; j<USB_COUNT; j++) {
      double gb = volume_size_gb(j);
      double diff;

      if(gb <= 0) {
        continue;
      }
      diff = gb - entries[i].size_gb;
      if(diff < 0) {
        diff = -diff;
      }
      if(diff <= entries[i].size_gb * TOLERANCE &&
         (best < 0 || diff < best_diff)) {
        best = j;
        best_diff = diff;
      }
    }
    entries[i].new_idx = best;
    entries[i].matched = best >= 0;
  }

  for(i=0; i<count; i++) {
    if(entries[i].new_idx < 0) {
      continue;
    }
    for(j=i+1; j<count; j++) {
      if(entries[j].new_idx == entries[i].new_idx) {
        entries[i].new_idx = -1;
        entries[i].matched = 0;
        entries[j].new_idx = -1;
        entries[j].matched = 0;
      }
    }
  }
}


static int
update_map(const char *path, const char *text, size_t len,
           struct entry *entries, int count, int *changed) {
  char *out;
  size_t i;
  int all_patchable = 1;

  *changed = 0;
  for(i=0; i<(size_t)count; i++) {
    struct entry *e = &entries[i];

    if(e->matched && e->new_idx != e->last_idx) {
      e->changed = 1;
      (*changed)++;
      if(e->dev_pos < 0) {
        all_patchable = 0;
      }
    }
  }
  if(*changed == 0) {
    return 0;
  }

  if(all_patchable) {
    out = malloc(len + 1);
    if(out == NULL) {
      return -1;
    }
    memcpy(out, text, len);
    for(i=0; i<(size_t)count; i++) {
      if(entries[i].changed) {
        out[entries[i].dev_pos] = (char)('0' + entries[i].new_idx);
      }
    }
    if(write_file(path, out, len)) {
      free(out);
      return -1;
    }
    free(out);
    return 0;
  }

  /* A line without a dev token gets the canonical line in its place. */
  {
    size_t cap = len + (size_t)count * 64;
    size_t used = 0;
    size_t at = 0;
    int next = 0;

    out = malloc(cap);
    if(out == NULL) {
      return -1;
    }
    while(next < count) {
      struct entry *e = &entries[next];
      char line[128];
      size_t n;

      if(e->line_start > at) {
        n = e->line_start - at;
        memcpy(out + used, text + at, n);
        used += n;
        at = e->line_start;
      }
      if(e->line_end < at) {
        next++;
        continue;
      }
      if(e->changed) {
        int newline = e->line_end > e->line_start &&
                      text[e->line_end - 1] == '\n';

        n = (size_t)snprintf(line, sizeof(line), "%s %s /mnt/usb%d%s",
                             e->name, e->size_text, e->new_idx,
                             newline ? "\n" : "");
        if(used + n >= cap) {
          free(out);
          return -1;
        }
        memcpy(out + used, line, n);
        used += n;
      } else {
        n = e->line_end - e->line_start;
        if(used + n >= cap) {
          free(out);
          return -1;
        }
        memcpy(out + used, text + e->line_start, n);
        used += n;
      }
      at = e->line_end;
      next++;
    }
    if(len - at > 0) {
      memcpy(out + used, text + at, len - at);
      used += len - at;
    }
    if(write_file(path, out, used)) {
      free(out);
      return -1;
    }
    (void)at;
    free(out);
  }
  return 0;
}


struct out {
  char *data;
  size_t len;
  size_t cap;
};


static int
out_add(struct out *o, const char *text, size_t n) {
  size_t want = o->len + n + 1;

  if(want > o->cap) {
    size_t cap = o->cap ? o->cap : 4096;
    char *grown;

    while(cap < want) {
      cap *= 2;
    }
    if((grown=realloc(o->data, cap)) == NULL) {
      return -1;
    }
    o->data = grown;
    o->cap = cap;
  }
  memcpy(o->data + o->len, text, n);
  o->len += n;
  o->data[o->len] = '\0';
  return 0;
}


/*
 * Rewrite every /mnt/usb<digit> token whose old mount has moved. The move
 * table is read from the original digit, so a swap between two drives maps
 * each path once and correctly.
 */
static int
rewrite_text(const char *text, size_t len, const int *move_to,
             char **result, size_t *result_len, int *changed) {
  struct out o = {NULL, 0, 0};
  size_t i;
  size_t copy_from = 0;

  *changed = 0;
  for(i=0; i<len; i++) {
    int digit;
    int to;

    if(text[i] != '/' || i + 9 > len || memcmp(text + i, "/mnt/usb", 8)) {
      continue;
    }
    if(i > 0 && (isalnum((unsigned char)text[i - 1]) || text[i - 1] == '_')) {
      continue;
    }
    if(!isdigit((unsigned char)text[i + 8])) {
      continue;
    }
    if(i + 9 < len && isdigit((unsigned char)text[i + 9])) {
      continue;
    }
    digit = text[i + 8] - '0';
    if(digit < 0 || digit >= USB_COUNT || move_to[digit] < 0) {
      continue;
    }
    to = move_to[digit];
    if(out_add(&o, text + copy_from, i - copy_from) ||
       out_add(&o, "/mnt/usb", 8) ||
       out_add(&o, (char[]){ (char)('0' + to) }, 1)) {
      free(o.data);
      return -1;
    }
    (*changed)++;
    i += 8;
    copy_from = i + 1;
  }
  if(out_add(&o, text + copy_from, len - copy_from)) {
    free(o.data);
    return -1;
  }
  *result = o.data;
  *result_len = o.len;
  return 0;
}


/*
 * Rewrite one config file. Returns 0 when absent or unchanged, the number
 * of tokens replaced when rewritten, -1 on failure.
 */
static int
rewrite_file(const char *console_path, const int *move_to, int *any) {
  char path[PATH_LEN];
  char *text;
  char *fixed;
  size_t fixed_len;
  long len;
  int changed;

  under_root(path, sizeof(path), console_path);
  if(access(path, F_OK)) {
    return 0;
  }
  if((text=read_file(path, &len)) == NULL) {
    return -1;
  }
  if(rewrite_text(text, (size_t)len, move_to, &fixed, &fixed_len, &changed)) {
    free(text);
    return -1;
  }
  free(text);
  if(changed == 0) {
    free(fixed);
    return 0;
  }
  if(write_file(path, fixed, fixed_len)) {
    free(fixed);
    return -1;
  }
  free(fixed);
  *any += changed;
  return changed;
}


/* Same rule as retro_links: the lowest folder named PPSA99169 with ES-DE. */
static int
find_app(char *console_app, size_t len) {
  char base[PATH_LEN];
  char real_base[PATH_LEN];
  char candidate[PATH_LEN];
  char probe[PATH_LEN];
  char best[PATH_LEN];
  struct dirent *ent;
  DIR *dir;
  int found = 0;

  snprintf(base, sizeof(base), "/data/homebrew");
  under_root(real_base, sizeof(real_base), base);
  if((dir=opendir(real_base)) == NULL) {
    return -1;
  }
  best[0] = '\0';
  while((ent=readdir(dir))) {
    if(strncmp(ent->d_name, APP_NAME, strlen(APP_NAME))) {
      continue;
    }
    snprintf(candidate, sizeof(candidate), "%s/%s", real_base, ent->d_name);
    if(!is_dir(candidate)) {
      continue;
    }
    snprintf(probe, sizeof(probe), "%s/es-de/ES-DE/settings/es_settings.xml",
             candidate);
    if(access(probe, F_OK)) {
      continue;
    }
    if(!found || strcmp(ent->d_name, best) < 0) {
      snprintf(best, sizeof(best), "%s", ent->d_name);
      found = 1;
    }
  }
  closedir(dir);
  if(!found) {
    return -1;
  }
  snprintf(console_app, len, "%s/%s", base, best);
  return 0;
}


static FILE *g_log;

static void
answer(const char *format, ...) {
  char line[PATH_LEN * 2];
  va_list args;

  va_start(args, format);
  vsnprintf(line, sizeof(line), format, args);
  va_end(args);
  printf("%s\n", line);
  fflush(stdout);
  if(g_log != NULL) {
    fprintf(g_log, "%s\n", line);
    fflush(g_log);
  }
}


int
main(int argc, char **argv) {
  char map_path[PATH_LEN];
  char log_path[PATH_LEN];
  char *map_text;
  struct entry entries[MAX_ENTRIES];
  int count = 0;
  int malformed = 0;
  int move_to[USB_COUNT];
  int moves = 0;
  int files = 0;
  int paths = 0;
  int map_changed = 0;
  long map_len;
  size_t at = 0;
  char app[PATH_LEN];
  char base[PATH_LEN];
  char path[PATH_LEN];
  int i;

  (void)argc;
  (void)argv;
  init_root();

  under_root(log_path, sizeof(log_path), "/data/storage-map.log");
  g_log = fopen(log_path, "a");

  under_root(map_path, sizeof(map_path), "/data/storages.map");
  if((map_text=read_file(map_path, &map_len)) == NULL) {
    answer("storage-map no_map");
    if(g_log) fclose(g_log);
    return 0;
  }
  while(at < (size_t)map_len) {
    size_t next = parse_line(map_text, (size_t)map_len, at, entries, &count, &malformed);
    if(next <= at) {
      break;
    }
    at = next;
  }
  if(malformed) {
    answer("storage-map malformed %s", shown(map_path));
    free(map_text);
    if(g_log) fclose(g_log);
    return 1;
  }

  resolve_entries(entries, count);
  for(i=0; i<USB_COUNT; i++) {
    move_to[i] = -1;
  }
  for(i=0; i<count; i++) {
    struct entry *e = &entries[i];

    if(!e->matched || e->last_idx < 0 || e->new_idx == e->last_idx) {
      continue;
    }
    if(move_to[e->last_idx] >= 0 && move_to[e->last_idx] != e->new_idx) {
      answer("storage-map conflict /mnt/usb%d", e->last_idx);
      continue;
    }
    move_to[e->last_idx] = e->new_idx;
    moves++;
    answer("storage-map move %s /mnt/usb%d -> /mnt/usb%d",
           e->name, e->last_idx, e->new_idx);
  }

  if(update_map(map_path, map_text, (size_t)map_len, entries, count, &map_changed)) {
    answer("storage-map failed %s", shown(map_path));
    free(map_text);
    if(g_log) fclose(g_log);
    return 1;
  }
  free(map_text);

  if(moves > 0) {
    if(!find_app(app, sizeof(app))) {
      int changed;
      const char *rel[] = {
        "config/retroarch.cfg",
        "es-de/ES-DE/settings/es_settings.xml",
        "es-de/ES-DE/custom_systems/es_systems.xml",
      };

      for(i=0; i<3; i++) {
        snprintf(path, sizeof(path), "%s/%s", app, rel[i]);
        changed = rewrite_file(path, move_to, &paths);
        if(changed < 0) {
          answer("storage-map failed %s", path);
          if(g_log) fclose(g_log);
          return 1;
        }
        if(changed > 0) {
          answer("storage-map rewrote %s paths=%d", path, changed);
          files++;
        }
      }
      snprintf(base, sizeof(base), "%s/playlists", app);
      {
        struct dirent *ent;
        DIR *dir;
        char real_base[PATH_LEN];

        under_root(real_base, sizeof(real_base), base);
        if((dir=opendir(real_base)) != NULL) {
          while((ent=readdir(dir))) {
            size_t n = strlen(ent->d_name);

            if(n < 5 || strcmp(ent->d_name + n - 4, ".lpl")) {
              continue;
            }
            snprintf(path, sizeof(path), "%s/%s", base, ent->d_name);
            changed = rewrite_file(path, move_to, &paths);
            if(changed < 0) {
              closedir(dir);
              answer("storage-map failed %s", path);
              if(g_log) fclose(g_log);
              return 1;
            }
            if(changed > 0) {
              answer("storage-map rewrote %s paths=%d", path, changed);
              files++;
            }
          }
          closedir(dir);
        }
      }
    }

    {
      const char *configs[] = {
        "/data/prosperoeden/config/prosperoeden.json",
        "/data/eglantineps5/config/eglantineps5.json",
      };

      for(i=0; i<2; i++) {
        int changed = rewrite_file(configs[i], move_to, &paths);

        if(changed < 0) {
          answer("storage-map failed %s", configs[i]);
          if(g_log) fclose(g_log);
          return 1;
        }
        if(changed > 0) {
          answer("storage-map rewrote %s paths=%d", configs[i], changed);
          files++;
        }
      }
    }
    answer("storage-map set moves=%d files=%d paths=%d map=%d",
           moves, files, paths, map_changed);
  } else {
    answer("storage-map unchanged");
  }

  if(g_log) fclose(g_log);
  return 0;
}
