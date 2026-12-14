CC     = gcc
SRCDIR = ../src

CFLAGS = -Wall -Wextra -Wpedantic -Wshadow -Wundef \
         -std=c11 -O2 -g \
         -I. \
         -I$(SRCDIR)/include \
         -I$(SRCDIR)/config \
         -I$(SRCDIR)/core \
         -I$(SRCDIR)/core/api \
         -I$(SRCDIR)/core/storage \
         -I$(SRCDIR)/core/helper \
         -I$(SRCDIR)/core/async \
         -I$(SRCDIR)/platform \
         -I$(SRCDIR)/drivers \
         -I$(SRCDIR)/drivers/linux \
         -I$(SRCDIR)/drivers/mock \
         -I$(SRCDIR)/drivers/sd

SRC = runner.c \
      test_crc.c \
      test_storage.c \
      test_fault.c \
      test_durable_async.c \
      $(SRCDIR)/config/config.c \
      $(SRCDIR)/core/api/api.c \
      $(SRCDIR)/core/storage/storage.c \
      $(SRCDIR)/core/helper/helper.c \
      $(SRCDIR)/core/async/zinf_async.c \
      $(SRCDIR)/drivers/linux/linux_driver.c \
      $(SRCDIR)/drivers/mock/ram_driver.c \
      $(SRCDIR)/drivers/sd/sd_driver.c \
      $(SRCDIR)/platform/platform_linux.c

OUT = run_tests

CSV_SRC = test_fault_csv.c \
          $(SRCDIR)/config/config.c \
          $(SRCDIR)/core/api/api.c \
          $(SRCDIR)/core/storage/storage.c \
          $(SRCDIR)/core/helper/helper.c \
          $(SRCDIR)/drivers/linux/linux_driver.c \
          $(SRCDIR)/drivers/mock/ram_driver.c \
          $(SRCDIR)/platform/platform_linux.c

CSV_OUT = run_fault_csv

XLSX_LIBS := $(shell pkg-config --libs xlsxwriter 2>/dev/null || echo -lxlsxwriter)

REAL_SRC = test_realistic.c \
           $(SRCDIR)/config/config.c \
           $(SRCDIR)/core/api/api.c \
           $(SRCDIR)/core/storage/storage.c \
           $(SRCDIR)/core/helper/helper.c \
           $(SRCDIR)/drivers/linux/linux_driver.c \
           $(SRCDIR)/drivers/mock/ram_driver.c \
           $(SRCDIR)/platform/platform_linux.c

REAL_OUT = run_realistic

ADV_SRC = test_advanced.c \
          $(SRCDIR)/config/config.c \
          $(SRCDIR)/core/api/api.c \
          $(SRCDIR)/core/storage/storage.c \
          $(SRCDIR)/core/helper/helper.c \
          $(SRCDIR)/drivers/linux/linux_driver.c \
          $(SRCDIR)/drivers/mock/ram_driver.c \
          $(SRCDIR)/platform/platform_linux.c

ADV_OUT = run_advanced

.PHONY: all run csv csv-fuzz realistic realistic-brutal advanced clean

all: $(OUT)

$(OUT): $(SRC) framework.h $(wildcard $(SRCDIR)/config/*.h $(SRCDIR)/include/*.h $(SRCDIR)/core/*/*.h $(SRCDIR)/drivers/*/*.h)
	$(CC) $(CFLAGS) $(SRC) -o $(OUT) -lpthread

run: $(OUT)
	./$(OUT)

$(CSV_OUT): $(CSV_SRC) $(wildcard $(SRCDIR)/config/*.h $(SRCDIR)/include/*.h $(SRCDIR)/core/*/*.h $(SRCDIR)/drivers/*/*.h)
	$(CC) $(CFLAGS) $(CSV_SRC) -o $(CSV_OUT) $(XLSX_LIBS)

csv: $(CSV_OUT)
	./$(CSV_OUT) -M -n 100000 -o fault_results

csv-fuzz: $(CSV_OUT)
	./$(CSV_OUT) -M -R -n 1000000 -r 42 -o fault_results_fuzz

$(REAL_OUT): $(REAL_SRC) $(wildcard $(SRCDIR)/config/*.h $(SRCDIR)/include/*.h $(SRCDIR)/core/*/*.h $(SRCDIR)/drivers/*/*.h)
	$(CC) $(CFLAGS) $(REAL_SRC) -o $(REAL_OUT) -lm

realistic: $(REAL_OUT)
	./$(REAL_OUT) -n 1000 -v

realistic-brutal: $(REAL_OUT)
	./$(REAL_OUT) -n 5000 -e 0.05 -v

$(ADV_OUT): $(ADV_SRC) $(wildcard $(SRCDIR)/config/*.h $(SRCDIR)/include/*.h $(SRCDIR)/core/*/*.h $(SRCDIR)/drivers/*/*.h)
	$(CC) $(CFLAGS) $(ADV_SRC) -o $(ADV_OUT) $(XLSX_LIBS) -lm

advanced: $(ADV_OUT)
	./$(ADV_OUT) -o advanced_results

clean:
	rm -f $(OUT) $(CSV_OUT) $(REAL_OUT) $(ADV_OUT) \
	      fault_results.csv fault_results.csv.gz fault_results_fuzz.csv.gz \
	      advanced_results.xlsx \
	      /var/tmp/zinf_test.img /var/tmp/zinf_fault.img /var/tmp/zinf_csv_fault.img \
	      /var/tmp/zinf_advanced_loopback.img
