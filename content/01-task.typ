// 01-task.typ — бланк «ЗАДАНИЕ на курсовой проект»
// ВятГУ, ФАВТ, кафедра ЭВМ (СТП ВятГУ 102-2004, п. 3.4, пример А.2)
//
// Файл-модуль: данные задания и функция task-page() для вставки бланка
// в пояснительную записку (main.typ). Поля, рамку и штамп задаёт документ.

// 1. Данные бланка — меняйте только этот блок
#let assignment = (
  student_full: "Черкасову Александру Андреевичу",
  student_short: "А. А. Черкасов",
  student_name_size: 11pt,
  discipline: "Проектирование систем на ПЛИС",
  specialty: "09.03.01 – Информатика и вычислительная техника",
  profile: "Инженерия программного и аппаратного обеспечения",
  course: "3",
  group: "ИВТб-3301-05-00",
  study_form: "очная",
  supervisor: "А. К. Крутиков",
  consultant: "",
  head_of_chair: "М. Л. Долженкова",
  approval_year: "2026",
  issue_date: "24.09.2026",
  deadline_date: "26.12.2026",
  topic: "Разработка аппаратно-программного комплекса настольного робота-компаньона на двухмикроконтроллерной платформе с системой технического зрения",
  input_data: "Требования к настольному роботу-компаньону. Технические характеристики отладочных плат Waveshare ESP32-P4-WIFI6-DEV-KIT и ESP32-S3, дисплея MIPI-DSI 800×480, камеры OV5647, драйверов двигателей и энкодеров. Архитектура двухмикроконтроллерной системы. Требования к каналу связи с персональным компьютером и к передаче видеопотока с камеры и аудиопотока с микрофона. Документация ESP-IDF, LVGL, esp-dl, протоколов потоковой передачи данных и локальных моделей машинного обучения.",
  sections: "Анализ предметной области и обзор настольных роботов. Разработка структурной и функциональной схем робота. Проектирование аппаратной части: компоновка, система питания, подключение дисплея, камеры и двигателей, корпус. Разработка встроенного ПО ESP32-P4: дисплей, камера, сенсорный ввод, LP-ядро, графический интерфейс. Разработка ПО ESP32-S3: управление головой и колёсами, драйверы двигателей, обратная связь. Разработка подсистемы технического зрения и трекинга лица. Разработка протокола обмена командами между контроллерами. Подключение робота к компьютеру: выбор способа соединения и разработка канала связи. Выбор протокола передачи видеопотока с камеры и аудиопотока с микрофона на компьютер для обработки данных локальными моделями или через API. Разработка программной части на компьютере: приём потоков, обработка данных и возврат результатов на робота. Тестирование и отладка на макете и в эмуляторе.",
  graphics: "Структурная схема робота (А2), схема электрическая соединений и питания робота (А2), функциональная схема подсистемы технического зрения (А2), алгоритм функционирования встроенного ПО (А2), архитектура графического интерфейса и композитора (А2).",
)

// 2. Вспомогательные элементы

// Пояснение под строкой таблицы.
#let caption(body) = text(size: 6.5pt, style: "italic")[#body]

// Ячейка с нижним подчёркиванием.
#let underlined(body: [], colspan: 1, align: center) = table.cell(
  colspan: colspan,
  align: align,
  stroke: (bottom: 0.5pt),
)[#body]

// Пара строк таблицы подписей: строка подписи и строка пояснений.
#let sig-pair(role, name) = (
  [#role],
  underlined(),
  [/],
  underlined(body: [#name]),
  [/],
  underlined(),
  [],
  caption[подпись],
  [],
  caption[И.О. Фамилия],
  [],
  caption[дата],
)

// Единая таблица подписей.
#let sig-block(supervisor, consultant, student) = table(
  columns: (30mm, 36mm, 4mm, 42mm, 4mm, 24mm),
  stroke: none,
  inset: (x: 0.5mm, y: 1.2mm),
  align: (left + horizon, center + horizon, center + horizon, center + horizon, center + horizon, center + horizon),
  row-gutter: 2pt,
  ..sig-pair("Руководитель", supervisor),
  table.cell(colspan: 6)[#v(1.5mm)],
  ..sig-pair("Задание принял", student),
)

// Шапка бланка.
#let header() = align(center)[
  #set text(size: 9.5pt)
  #set par(leading: 0.3em)
  МИНИСТЕРСТВО НАУКИ И ВЫСШЕГО ОБРАЗОВАНИЯ РФ \
  ФГБОУ ВО «ВЯТСКИЙ ГОСУДАРСТВЕННЫЙ УНИВЕРСИТЕТ» \
  ФАКУЛЬТЕТ АВТОМАТИКИ И ВЫЧИСЛИТЕЛЬНОЙ ТЕХНИКИ \
  КАФЕДРА ЭЛЕКТРОННЫХ ВЫЧИСЛИТЕЛЬНЫХ МАШИН
]

// Гриф утверждения.
#let approval(year, head_of_chair) = align(right)[
  #box(width: 70mm)[
    #set text(size: 10pt)
    #set par(leading: 0.4em)
    *УТВЕРЖДАЮ* \
    Заведующий кафедрой \
    ЭВМ #head_of_chair \
    «#box(width: 8mm, baseline: 2pt)[#line(length: 100%, stroke: 0.5pt)]» #box(width: 24mm, baseline: 2pt)[#line(length: 100%, stroke: 0.5pt)] #year г.
  ]
]

#let requisites-table(data) = table(
  columns: (21.89mm, 14.85mm, 41.6mm, 4.99mm, 81.59mm),
  stroke: none,
  inset: (x: 2mm, y: 1.2mm),
  align: left + horizon,
  table.cell(colspan: 2)[*по дисциплине*],
  underlined(body: [*#data.discipline*], colspan: 3),
  table.cell(colspan: 2)[],
  table.cell(colspan: 3, align: center)[#caption[полное название дисциплины]],
  [Студенту],
  table.cell(colspan: 4, align: left)[#text(size: data.student_name_size)[#data.student_full, обучающемуся на образовательной программе]],
  underlined(body: [*#data.specialty*], colspan: 5),
  underlined(body: [профиль: #data.profile], colspan: 5),
  table.cell(colspan: 5, align: center)[#caption[полное название образовательной программы]],
  underlined(body: [#data.course], colspan: 2),
  underlined(body: [*#data.group*], colspan: 2),
  underlined(body: [#data.study_form]),
  table.cell(colspan: 2, align: center)[#caption[курс обучения]],
  table.cell(colspan: 2, align: center)[#caption[группа]],
  table.cell(align: center)[#caption[форма обучения]],
)

// Таблица сроков.
#let dates-table(data) = table(
  columns: (auto, 40mm),
  stroke: none,
  inset: (x: 0.5mm, y: 1.2mm),
  align: (left + horizon, center + horizon),
  [Дата выдачи задания:],
  underlined(body: [*#data.issue_date*]),
  [Срок сдачи работы (проекта):],
  underlined(body: [*#data.deadline_date*]),
)

// 3. Бланк
#let task-sheet(data) = [
  // 3.1. Шапка
  #header()

  #v(1.5mm)

  // 3.2. Гриф утверждения
  #approval(data.approval_year, data.head_of_chair)

  #v(1mm)

  // 3.3. Заголовок
  #align(center)[
    #text(size: 12pt, weight: "bold")[ЗАДАНИЕ] \
    #text(size: 11pt, weight: "bold")[на курсовой проект]
  ]

  #v(1.5mm)

  // 3.4. Реквизиты
  #requisites-table(data)

  #v(1mm)

  // 3.5. Тема
  #block(width: 100%)[
    #set par(justify: true)
    *Тема работы (проекта):* #text(weight: "bold")[#data.topic]
  ]

  #v(1mm)

  // 3.6. Пункты задания
  #set enum(indent: 0pt, body-indent: 0.5em, spacing: 0.2em)
  #set par(justify: true)

  + *Исходные данные:* #data.input_data
  + *Основные разделы:* #data.sections
  + *Перечень графического материала (с точным указанием обязательных чертежей):* #data.graphics
  + Оформление пояснительной записки и чертежей производится в соответствии с требованиями СТП ВятГУ, ГОСТов и методическими указаниями по выполнению курсовых проектов по дисциплинам.

  #v(1.5mm)

  // 3.7. Сроки
  #dates-table(data)

  #v(1.5mm)

  // 3.8. Подписи
  #sig-block(data.supervisor, data.consultant, data.student_short)

  #v(2mm)
  #text(size: 10pt)[
    Примечание — Задание действительно в течение одного года с даты выдачи.
  ]
]

// 4. Лист задания для вставки в пояснительную записку.
#let task-page(data: assignment) = {
  set text(size: 12pt, font: "Liberation Serif", lang: "ru", hyphenate: false)
  set par(justify: true, leading: 0.45em, first-line-indent: 0em, spacing: 0.5em)
  task-sheet(data)
}
